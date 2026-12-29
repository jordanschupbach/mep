#include "ruby_lsp_extract.h"

#include "base/mem.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    StrView source;
    RubyDefinitions definitions;
} Extractor;

typedef struct Context {
    const struct Context *outer;
    RubySourceDefinition *namespace;
    bool singleton;
} Context;

typedef struct {
    const char *visibility;
    bool module_function;
} BodyState;

static bool is(TSNode node, const char *kind) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), kind) == 0;
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static StrView text(const Extractor *extractor, TSNode node) {
    if (ts_node_is_null(node)) return (StrView){0};
    uint32_t start = ts_node_start_byte(node);
    return sv_sub(extractor->source, start, ts_node_end_byte(node) - start);
}

static uint32_t named_children(TSNode node) {
    return ts_node_is_null(node) ? 0 : ts_node_named_child_count(node);
}

static StrView owner(const Context *ctx) {
    return ctx->namespace ? str_view(&ctx->namespace->fqn) : (StrView){0};
}

static void add_nesting(StrList *out, const Context *ctx) {
    if (!ctx || !ctx->namespace) return;
    add_nesting(out, ctx->outer);
    strlist_push(out, str_view(&ctx->namespace->fqn));
}

static Str qualified(StrView owner_name, StrView name) {
    if (sv_starts_with(name, sv_from_cstr("::"))) return str_from(sv_tail(name, 2));
    if (!owner_name.len) return str_from(name);
    Str result = str_from(owner_name);
    str_append_cstr(&result, "::");
    str_append(&result, name);
    return result;
}

static size_t last_separator(StrView name) {
    for (size_t i = name.len; i > 1; --i) {
        if (name.ptr[i - 2] == ':' && name.ptr[i - 1] == ':') return i - 2;
    }
    return SV_NPOS;
}

static StrView last_name(StrView name) {
    size_t split = last_separator(name);
    return split == SV_NPOS ? name : sv_tail(name, split + 2);
}

static RubySourceDefinition *definition(const Context *ctx, RubyDefinitionKind kind, StrView name,
                                        TSNode node, TSNode selection, bool documented) {
    RubySourceDefinition *def = xcalloc(1, sizeof(*def));
    def->kind = kind;
    def->name = str_from(name);
    def->owner = str_from(owner(ctx));
    add_nesting(&def->nesting, ctx);
    def->singleton = ctx->singleton;
    def->node = node;
    def->selection = selection;
    def->documented = documented;
    return def;
}

static RubySourceDefinition *named_definition(const Context *ctx, RubyDefinitionKind kind,
                                              StrView name, TSNode node, TSNode selection) {
    Str fqn = qualified(owner(ctx), name);
    StrView full = str_view(&fqn);
    RubySourceDefinition *def = definition(ctx, kind, last_name(full), node, selection, true);
    def->fqn = fqn;
    size_t split = last_separator(full);
    str_set(&def->owner, split == SV_NPOS ? (StrView){0} : sv_sub(full, 0, split));
    def->singleton = false;
    return def;
}

static void append_definition(Extractor *extractor, RubySourceDefinition *def) {
    array_push(&extractor->definitions, def);
}

static void copy_strings(StrList *out, const StrList *source) {
    for (size_t i = 0; i < source->len; ++i) strlist_push(out, str_view(&source->items[i]));
}

static RubySourceDefinition *copy_method(const RubySourceDefinition *source) {
    RubySourceDefinition *def = xcalloc(1, sizeof(*def));
    def->kind = source->kind;
    def->name = str_from(str_view(&source->name));
    def->owner = str_from(str_view(&source->owner));
    def->alias_of = str_from(str_view(&source->alias_of));
    def->attr = source->attr;
    def->visibility = source->visibility;
    def->node = source->node;
    def->selection = source->selection;
    def->documented = source->documented;
    def->singleton = true;
    copy_strings(&def->nesting, &source->nesting);
    for (size_t i = 0; i < source->params.len; ++i) {
        const RubyParam *param = &source->params.items[i];
        RubyParam copy = {.kind = param->kind, .name = str_from(str_view(&param->name)),
                          .def = str_from(str_view(&param->def))};
        array_push(&def->params, copy);
    }
    return def;
}

static void method(Extractor *extractor, TSNode node, const Context *ctx, const BodyState *state,
                   const char *visibility) {
    bool explicit_singleton = is(node, "singleton_method");
    StrView receiver = {0};
    if (explicit_singleton) {
        TSNode object = field(node, "object");
        if (is(object, "constant") || is(object, "scope_resolution")) receiver = text(extractor, object);
        else if (!is(object, "self")) return;
    }
    TSNode name = field(node, "name");
    RubySourceDefinition *def = definition(ctx, RUBY_DEF_METHOD, text(extractor, name), node, name, true);
    def->singleton = ctx->singleton || explicit_singleton;
    if (receiver.len && !sv_eq(receiver, last_name(owner(ctx)))) {
        str_free(&def->owner);
        def->owner = qualified(owner(ctx), receiver);
    }
    def->params = ruby_source_node_params(extractor->source, field(node, "parameters"));
    def->visibility = visibility ? visibility : state->visibility;
    if (sv_eq_cstr(str_view(&def->name), "initialize")) def->visibility = "private";
    if (state->module_function && !explicit_singleton && !ctx->singleton) {
        RubySourceDefinition *copy = copy_method(def);
        copy->visibility = NULL;
        append_definition(extractor, copy);
        def->visibility = "private";
    }
    append_definition(extractor, def);
}

typedef struct {
    StrView name;
    TSNode node;
} Symbol;
typedef ARRAY(Symbol) Symbols;

static Symbols symbols(const Extractor *extractor, TSNode args) {
    Symbols result = {0};
    uint32_t count = named_children(args);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode item = ts_node_named_child(args, i);
        StrView name = text(extractor, item);
        if (is(item, "simple_symbol") && name.len > 1) {
            Symbol entry = {sv_tail(name, 1), item};
            array_push(&result, entry);
        } else if ((is(item, "string") || is(item, "delimited_symbol")) && named_children(item) == 1) {
            TSNode content = ts_node_named_child(item, 0);
            if (is(content, "string_content")) {
                Symbol entry = {.name = text(extractor, content)};
                array_push(&result, entry);
            }
        }
    }
    return result;
}

static void body(Extractor *extractor, TSNode node, const Context *ctx);

static void namespace_body(Extractor *extractor, TSNode node, const Context *ctx,
                           RubySourceDefinition *def) {
    append_definition(extractor, def);
    Context inner = {.outer = ctx, .namespace = def};
    body(extractor, node, &inner);
}

static void class_or_module(Extractor *extractor, TSNode node, const Context *ctx, bool module) {
    TSNode name = field(node, "name");
    if (ts_node_is_null(name)) return;
    RubyDefinitionKind kind = module ? RUBY_DEF_MODULE : RUBY_DEF_CLASS;
    RubySourceDefinition *def = named_definition(ctx, kind, text(extractor, name), node, name);
    if (!module) {
        TSNode sup = field(node, "superclass");
        if (named_children(sup)) def->superclass = str_from(text(extractor, ts_node_named_child(sup, 0)));
    }
    namespace_body(extractor, field(node, "body"), ctx, def);
}

static void add_alias(Extractor *extractor, TSNode node, TSNode selection, const Context *ctx,
                      StrView name, StrView target) {
    RubySourceDefinition *def = definition(ctx, RUBY_DEF_ALIAS, name, node, selection, true);
    def->alias_of = str_from(target);
    append_definition(extractor, def);
}

static StrView strip_symbol(StrView name) {
    return name.len && name.ptr[0] == ':' ? sv_tail(name, 1) : name;
}

static bool factory_assignment(Extractor *extractor, TSNode node, TSNode left, TSNode right,
                               const Context *ctx) {
    if (!is(right, "call")) return false;
    StrView receiver = text(extractor, field(right, "receiver"));
    StrView method_name = text(extractor, field(right, "method"));
    bool structure = sv_eq_cstr(receiver, "Struct");
    bool data = sv_eq_cstr(receiver, "Data");
    bool klass = sv_eq_cstr(receiver, "Class");
    bool module = sv_eq_cstr(receiver, "Module");
    if (data ? !sv_eq_cstr(method_name, "define") :
               (!(structure || klass || module) || !sv_eq_cstr(method_name, "new"))) return false;

    RubySourceDefinition *def = named_definition(ctx, module ? RUBY_DEF_MODULE : RUBY_DEF_CLASS,
                                                 text(extractor, left), node, left);
    TSNode args = field(right, "arguments");
    if (klass && named_children(args)) {
        def->superclass = str_from(text(extractor, ts_node_named_child(args, 0)));
    } else if (structure) {
        def->superclass = str_from(sv_from_cstr("Struct"));
    }
    append_definition(extractor, def);
    Context inner = {.outer = ctx, .namespace = def};
    if (structure || data) {
        Symbols args_names = symbols(extractor, args);
        for (size_t i = 0; i < args_names.len; ++i) {
            RubySourceDefinition *attr = definition(&inner, RUBY_DEF_ATTR, args_names.items[i].name, args, args, false);
            attr->attr = structure ? "rw" : "r";
            append_definition(extractor, attr);
        }
        array_free(&args_names);
    }
    TSNode block = field(right, "block");
    if (!ts_node_is_null(block)) body(extractor, field(block, "body"), &inner);
    return true;
}

static void assignment(Extractor *extractor, TSNode node, const Context *ctx) {
    TSNode left = field(node, "left");
    if (!is(left, "constant") && !is(left, "scope_resolution")) return;
    TSNode right = field(node, "right");
    if (factory_assignment(extractor, node, left, right, ctx)) return;
    RubySourceDefinition *def = named_definition(ctx, RUBY_DEF_CONSTANT, text(extractor, left), node, left);
    StrView value = text(extractor, right);
    size_t newline = sv_find_char(value, '\n', 0);
    def->value = str_from(newline == SV_NPOS ? value : sv_sub(value, 0, newline));
    if (newline != SV_NPOS) str_append_cstr(&def->value, " ...");
    if (def->value.len > 80) {
        str_truncate(&def->value, 77);
        str_append_cstr(&def->value, "...");
    }
    append_definition(extractor, def);
}

static const char *visibility_name(StrView name) {
    if (sv_eq_cstr(name, "private")) return "private";
    if (sv_eq_cstr(name, "protected")) return "protected";
    if (sv_eq_cstr(name, "private_class_method")) return "private_class_method";
    return NULL;
}

static void set_body_state(BodyState *state, StrView name) {
    if (sv_eq_cstr(name, "module_function")) {
        state->module_function = true;
    } else if (sv_eq_cstr(name, "public") || sv_eq_cstr(name, "private") || sv_eq_cstr(name, "protected")) {
        state->visibility = visibility_name(name);
        state->module_function = false;
    }
}

static void update_visibility(Extractor *extractor, TSNode args, StrView name, const Context *ctx, BodyState *state) {
    uint32_t count = named_children(args);
    if (!count) {
        set_body_state(state, name);
        return;
    }
    bool module_function = sv_eq_cstr(name, "module_function");
    const char *visibility = visibility_name(name);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode arg = ts_node_named_child(args, i);
        if (is(arg, "method") || is(arg, "singleton_method")) {
            BodyState inner = *state;
            if (module_function) inner.module_function = true;
            method(extractor, arg, ctx, &inner, visibility);
            continue;
        }
        Symbols names = symbols(extractor, args);
        for (size_t j = 0; j < names.len; ++j) {
            for (size_t k = 0; k < extractor->definitions.len; ++k) {
                RubySourceDefinition *def = extractor->definitions.items[k];
                if (def->kind == RUBY_DEF_MODULE || def->kind == RUBY_DEF_CLASS || def->kind == RUBY_DEF_CONSTANT ||
                    !sv_eq(owner(ctx), str_view(&def->owner)) || !sv_eq(names.items[j].name, str_view(&def->name))) {
                    continue;
                }
                if (module_function) {
                    if (!def->singleton) {
                        append_definition(extractor, copy_method(def));
                        break;
                    }
                } else {
                    def->visibility = visibility;
                }
            }
        }
        array_free(&names);
        break;
    }
}

static void attributes(Extractor *extractor, TSNode node, TSNode args, const Context *ctx,
                       const BodyState *state, const char *kind) {
    Symbols names = symbols(extractor, args);
    for (size_t i = 0; i < names.len; ++i) {
        StrView name = names.items[i].name;
        TSNode selection = node;
        for (size_t j = 0; j < names.len; ++j) {
            if (!ts_node_is_null(names.items[j].node) && sv_eq(name, names.items[j].name)) {
                selection = names.items[j].node;
            }
        }
        RubySourceDefinition *def = definition(ctx, RUBY_DEF_ATTR, name, node, selection, true);
        def->attr = kind;
        def->visibility = state->visibility;
        append_definition(extractor, def);
    }
    array_free(&names);
}

static void call(Extractor *extractor, TSNode node, const Context *ctx, BodyState *state) {
    if (!ts_node_is_null(field(node, "receiver"))) return;
    StrView name = text(extractor, field(node, "method"));
    TSNode args = field(node, "arguments");
    if (sv_eq_cstr(name, "attr_accessor") || sv_eq_cstr(name, "attr_reader") ||
        sv_eq_cstr(name, "attr_writer") || sv_eq_cstr(name, "attr")) {
        attributes(extractor, node, args, ctx, state, sv_eq_cstr(name, "attr_accessor") ? "rw" :
                   sv_eq_cstr(name, "attr_writer") ? "w" : "r");
        return;
    }
    if ((sv_eq_cstr(name, "include") || sv_eq_cstr(name, "extend") || sv_eq_cstr(name, "prepend")) && ctx->namespace) {
        StrList *mixins = sv_eq_cstr(name, "extend") ? &ctx->namespace->extends : &ctx->namespace->includes;
        uint32_t count = named_children(args);
        for (uint32_t i = 0; i < count; ++i) {
            TSNode item = ts_node_named_child(args, i);
            if (is(item, "constant") || is(item, "scope_resolution") || is(item, "self")) {
                strlist_push(mixins, is(item, "self") ? sv_from_cstr("self") : text(extractor, item));
            }
        }
        return;
    }
    if (visibility_name(name) || sv_eq_cstr(name, "public") || sv_eq_cstr(name, "module_function")) {
        update_visibility(extractor, args, name, ctx, state);
        return;
    }
    TSNode block = field(node, "block");
    if (sv_eq_cstr(name, "alias_method") || sv_eq_cstr(name, "define_method")) {
        Symbols names = symbols(extractor, args);
        if (sv_eq_cstr(name, "alias_method")) {
            if (names.len == 2) add_alias(extractor, node, node, ctx, names.items[0].name, names.items[1].name);
        } else if (names.len) {
            RubySourceDefinition *def = definition(ctx, RUBY_DEF_METHOD, names.items[0].name, node, node, true);
            if (!ts_node_is_null(block)) def->params = ruby_source_node_params(extractor->source, field(block, "parameters"));
            append_definition(extractor, def);
        }
        array_free(&names);
        return;
    }
    if (!ts_node_is_null(block) && (sv_eq_cstr(name, "included") || sv_eq_cstr(name, "extended") ||
                                  sv_eq_cstr(name, "class_methods") || sv_eq_cstr(name, "refine") ||
                                  sv_eq_cstr(name, "concerning"))) {
        Context inner = *ctx;
        if (sv_eq_cstr(name, "class_methods")) inner.singleton = true;
        body(extractor, field(block, "body"), &inner);
    }
}

static void statement(Extractor *extractor, TSNode node, const Context *ctx, BodyState *state) {
    if (is(node, "module") || is(node, "class")) {
        class_or_module(extractor, node, ctx, is(node, "module"));
    } else if (is(node, "singleton_class")) {
        if (is(field(node, "value"), "self")) {
            Context inner = *ctx;
            inner.singleton = true;
            body(extractor, field(node, "body"), &inner);
        }
    } else if (is(node, "method") || is(node, "singleton_method")) {
        method(extractor, node, ctx, state, NULL);
    } else if (is(node, "alias")) {
        TSNode name = field(node, "name"), target = field(node, "alias");
        add_alias(extractor, node, name, ctx, strip_symbol(text(extractor, name)), strip_symbol(text(extractor, target)));
    } else if (is(node, "assignment")) {
        assignment(extractor, node, ctx);
    } else if (is(node, "identifier")) {
        set_body_state(state, text(extractor, node));
    } else if (is(node, "call")) {
        call(extractor, node, ctx, state);
    } else if (is(node, "if") || is(node, "unless") || is(node, "begin") || is(node, "then") ||
               is(node, "else") || is(node, "body_statement") || is(node, "parenthesized_statements")) {
        uint32_t count = named_children(node);
        for (uint32_t i = 0; i < count; ++i) statement(extractor, ts_node_named_child(node, i), ctx, state);
    }
}

static void body(Extractor *extractor, TSNode node, const Context *ctx) {
    BodyState state = {0};
    uint32_t count = named_children(node);
    for (uint32_t i = 0; i < count; ++i) statement(extractor, ts_node_named_child(node, i), ctx, &state);
}

RubyDefinitions ruby_source_definitions(StrView source, TSNode root) {
    Extractor extractor = {.source = source};
    Context ctx = {0};
    body(&extractor, root, &ctx);
    return extractor.definitions;
}

void ruby_source_definitions_free(RubyDefinitions *definitions) {
    for (size_t i = 0; i < definitions->len; ++i) {
        RubySourceDefinition *def = definitions->items[i];
        str_free(&def->name);
        str_free(&def->owner);
        str_free(&def->fqn);
        str_free(&def->superclass);
        str_free(&def->value);
        str_free(&def->alias_of);
        strlist_free(&def->nesting);
        strlist_free(&def->includes);
        strlist_free(&def->extends);
        ruby_lsp_params_free(&def->params);
        free(def);
    }
    array_free(definitions);
}
