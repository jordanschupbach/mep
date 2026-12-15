#include "ruby_lsp_target.h"

#include "base/fs.h"
#include "ruby_lsp_cache.h"
#include "ruby_lsp_cursor.h"
#include "ruby_lsp_paths.h"

#include <string.h>

static bool is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

static TSNode field(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, (uint32_t)strlen(name));
}

static StrView text(StrView source, TSNode node) {
    uint32_t start = ts_node_start_byte(node);
    return sv_sub(source, start, ts_node_end_byte(node) - start);
}

static RubyTypeName type_view(const RubyInferredType *type) {
    return (RubyTypeName){str_view(&type->name), str_view(&type->element), type->meta};
}

static void require_target(RubyTarget *target, TSNode parent, StrView file, const StrView *extra, size_t extra_count,
                           const RubyRequireView *requirements, size_t count) {
    if (!is(parent, "string")) return;
    TSPoint start = ts_node_start_point(parent);
    for (size_t i = 0; i < count; ++i) {
        const RubyRequireView *item = &requirements[i];
        if (item->range.line != (int)start.row || item->range.col != (int)start.column) continue;
        target->kind = RUBY_TARGET_REQUIRE;
        target->node = parent;
        StrList roots = {0};
        if (!item->relative && !path_is_absolute(item->name) &&
            !sv_starts_with(item->name, SV_LIT("./")) && !sv_starts_with(item->name, SV_LIT("../"))) {
            roots = ruby_index_load_paths(file, extra, extra_count);
        }
        target->require_path = ruby_lsp_resolve_require(item->name, item->relative, file, &roots);
        strlist_free(&roots);
        return;
    }
}

static void constant_target(RubyTarget *target, const RubyInferOps *doc, TSNode parent, uint32_t offset) {
    bool qualified = is(parent, "scope_resolution") && ts_node_eq(field(parent, "name"), target->node);
    StrView name = qualified ? text(doc->source, parent) : target->name;
    RubyCursorContext context = ruby_lsp_cursor_context(doc->source, doc->root, offset);
    ARRAY(StrView) nesting = {0};
    for (size_t i = 0; i < context.nesting.len; ++i) array_push(&nesting, str_view(&context.nesting.items[i]));
    Str fqn = ruby_world_resolve(doc->world, name, nesting.items, nesting.len);
    array_free(&nesting);
    strlist_free(&context.nesting);
    if (fqn.len) {
        target->kind = RUBY_TARGET_CONSTANT;
        target->name = name;
        if (qualified) target->node = parent;
        bool meta = ruby_world_has_namespace(doc->world, str_view(&fqn));
        target->definitions = ruby_world_group(doc->world, meta ? RUBY_WORLD_NAMESPACES : RUBY_WORLD_CONSTANTS,
                                               str_view(&fqn));
        if (meta) {
            target->type.name = fqn;
            target->type.meta = true;
            return;
        }
    }
    str_free(&fqn);
}

static void ivar_target(RubyTarget *target, const RubyInferOps *doc, uint32_t offset) {
    target->kind = RUBY_TARGET_IVAR;
    target->type = ruby_infer_ivar(doc, target->name, offset, 0);
    RubyInferredType self = ruby_infer_self(doc, offset);
    StrView name = sv_tail(target->name, 1);
    RubyWorldMatches matches = ruby_world_methods(doc->world, str_view(&self.name), false, &name);
    for (size_t i = 0; i < matches.len; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(doc->world, matches.items[i]);
        if (symbol && symbol->kind == RUBY_DEF_ATTR) array_push(&target->definitions, symbol->definition);
    }
    ruby_world_matches_free(&matches);
    ruby_inferred_type_free(&self);
}

static void append_top_methods(RubyTarget *target, const RubyWorld *world) {
    RubyWorldMatches methods = ruby_world_group(world, RUBY_WORLD_TOP_LEVEL, (StrView){0});
    for (size_t i = 0; i < methods.len; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, methods.items[i]);
        if (symbol && sv_eq(symbol->name, target->name)) array_push(&target->definitions, symbol->definition);
    }
    ruby_world_matches_free(&methods);
}

static void call_target(RubyTarget *target, const RubyInferOps *doc, TSNode parent, uint32_t offset) {
    TSNode receiver = field(parent, "receiver");
    bool implicit = ts_node_is_null(receiver);
    target->type = implicit ? ruby_infer_self(doc, offset) :
        ruby_infer_expression(doc, doc->source, receiver, ts_node_start_byte(parent), 0);
    target->definitions = ruby_infer_lookup(doc->world, type_view(&target->type), target->name);
    if (target->type.meta && sv_eq_cstr(target->name, "new") && target->definitions.len) {
        const RubyWorldSymbol *first = ruby_world_symbol(doc->world, target->definitions.items[0]);
        target->constructor = first && sv_eq_cstr(first->name, "initialize");
    }
    if (!target->definitions.len && !implicit && !target->type.name.len) {
        ruby_world_matches_free(&target->definitions);
        target->definitions = ruby_world_methods_named(doc->world, target->name);
    }
    if (!target->definitions.len && implicit) append_top_methods(target, doc->world);
    if (target->definitions.len) target->kind = RUBY_TARGET_METHOD;
}

static void bare_target(RubyTarget *target, const RubyInferOps *doc, uint32_t offset) {
    uint32_t end = ts_node_end_byte(target->node);
    RubyLocals locals = ruby_lsp_locals(doc->source, doc->root, offset > end ? offset : end);
    for (size_t i = 0; i < locals.len; ++i) {
        if (!sv_eq(target->name, locals.items[i].name)) continue;
        target->kind = RUBY_TARGET_LOCAL;
        target->local = locals.items[i];
        break;
    }
    if (target->kind == RUBY_TARGET_LOCAL) {
        for (size_t i = locals.len; i > 0; --i) {
            const RubyLocal *local = &locals.items[i - 1];
            if (!sv_eq(target->name, local->name) || ts_node_start_byte(local->definition) > offset) continue;
            ruby_inferred_type_free(&target->type);
            target->type = ruby_infer_local_type(doc, local, offset, 0);
            if (target->type.name.len) break;
        }
        ruby_lsp_locals_free(&locals);
        return;
    }
    ruby_lsp_locals_free(&locals);
    RubyInferredType self = ruby_infer_self(doc, offset);
    target->definitions = ruby_infer_lookup(doc->world, type_view(&self), target->name);
    if (!target->definitions.len) append_top_methods(target, doc->world);
    if (target->definitions.len) {
        target->kind = RUBY_TARGET_METHOD;
        target->type = self;
    } else {
        ruby_inferred_type_free(&self);
    }
}

RubyTarget ruby_lsp_target(const RubyInferOps *doc, uint32_t offset, StrView file, const StrView *extra,
                           size_t extra_count, const RubyRequireView *requirements, size_t require_count) {
    RubyTarget target = {.node = ruby_lsp_cursor_word(doc->root, offset)};
    if (ts_node_is_null(target.node)) return target;
    TSNode node = target.node;
    TSNode parent = ts_node_parent(node);
    target.name = text(doc->source, node);
    if (is(node, "string_content")) {
        require_target(&target, parent, file, extra, extra_count, requirements, require_count);
    } else if (is(node, "self")) {
        target.kind = RUBY_TARGET_SELF;
        target.type = ruby_infer_self(doc, offset);
    } else if (is(node, "instance_variable")) {
        ivar_target(&target, doc, offset);
    } else if (is(node, "constant")) {
        constant_target(&target, doc, parent, offset);
    } else if (is(node, "identifier")) {
        if ((is(parent, "method") || is(parent, "singleton_method")) && ts_node_eq(field(parent, "name"), node)) {
            const RubyWorldSymbol *method = ruby_world_method_selection(doc->world, doc->file, ts_node_start_point(node));
            if (method) {
                target.kind = RUBY_TARGET_METHOD;
                array_push(&target.definitions, method->definition);
            }
        } else if (is(parent, "call") && ts_node_eq(field(parent, "method"), node)) {
            call_target(&target, doc, parent, offset);
        } else {
            bare_target(&target, doc, offset);
        }
    }
    return target;
}

void ruby_lsp_target_free(RubyTarget *target) {
    ruby_world_matches_free(&target->definitions);
    ruby_inferred_type_free(&target->type);
    str_free(&target->require_path);
}
