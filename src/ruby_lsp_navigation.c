#include "ruby_lsp_navigation.h"

#include "base/map.h"
#include "ruby_lsp_markdown.h"

#include <string.h>

static bool is(TSNode node, const char *type) {
    return !ts_node_is_null(node) && strcmp(ts_node_type(node), type) == 0;
}

RubySourceRange ruby_navigation_range(TSNode node) {
    if (ts_node_is_null(node)) return (RubySourceRange){0};
    TSPoint start = ts_node_start_point(node), end = ts_node_end_point(node);
    return (RubySourceRange){(int)start.row, (int)start.column, (int)end.row, (int)end.column};
}

static RubyTypeName target_type(const RubyTarget *target) {
    return (RubyTypeName){str_view(&target->type.name), str_view(&target->type.element), target->type.meta};
}

static Str definition_markdown(const RubyWorldSymbol *symbol, StrView file, StrView alias) {
    RubyDocSymbol view = ruby_lsp_doc_symbol(symbol);
    return ruby_lsp_definition_markdown(&view, file, alias);
}

static Str constant_hover(const RubyWorld *world, StrView file, const RubyWorldMatches *matches) {
    const RubyWorldSymbol *best = NULL;
    for (size_t i = 0; i < matches->len; ++i) {
        const RubyWorldSymbol *candidate = ruby_world_symbol(world, matches->items[i]);
        if (candidate && (!best || (candidate->doc && (!best->doc || ruby_yard_empty(best->doc))))) best = candidate;
    }
    return best ? definition_markdown(best, file, (StrView){0}) : (Str){0};
}

static Str method_hover(const RubyWorld *world, StrView file, const RubyTarget *target) {
    Str result = {0}, owner = {0};
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < target->definitions.len && strmap_len(&seen) < 4; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, target->definitions.items[i]);
        if (!symbol) continue;
        str_set(&owner, symbol->owner);
        str_push(&owner, symbol->singleton ? '.' : '#');
        bool added;
        strmap_put(&seen, str_view(&owner), &added);
        if (!added) continue;
        if (result.len) str_append_cstr(&result, "\n\n---\n\n");
        Str text = definition_markdown(symbol, file, target->constructor ? SV_LIT("new") : (StrView){0});
        str_append(&result, str_view(&text));
        str_free(&text);
    }
    str_free(&owner);
    strmap_free(&seen);
    return result;
}

static Str variable_hover(const RubyWorld *world, const RubyTarget *target) {
    bool self = target->kind == RUBY_TARGET_SELF;
    Str result = str_from(SV_LIT("```ruby\n"));
    str_append(&result, self ? SV_LIT("self") : target->name);
    if (self || target->type.name.len) {
        Str label = ruby_type_label(target_type(target));
        str_append_cstr(&result, ": ");
        str_append(&result, str_view(&label));
        str_free(&label);
    }
    str_append_cstr(&result, "\n```");
    if (!self) {
        str_append_cstr(&result, "\n*instance variable*");
        const RubyWorldSymbol *symbol = target->definitions.len ?
            ruby_world_symbol(world, target->definitions.items[0]) : NULL;
        if (symbol && symbol->doc) {
            Str yard = ruby_yard_markdown(symbol->doc, (StrView){0});
            if (yard.len) {
                str_append_cstr(&result, "\n\n");
                str_append(&result, str_view(&yard));
            }
            str_free(&yard);
        }
    }
    return result;
}

RubyNavigationHover ruby_navigation_hover(const RubyInferOps *doc, StrView file, const RubyTarget *target) {
    RubyNavigationHover result = {.range = ruby_navigation_range(target->node)};
    switch (target->kind) {
    case RUBY_TARGET_NONE: return (RubyNavigationHover){0};
    case RUBY_TARGET_METHOD:
        if (!target->definitions.len) return result;
        result.text = method_hover(doc->world, file, target);
        break;
    case RUBY_TARGET_CONSTANT:
        if (!target->definitions.len) return result;
        result.text = constant_hover(doc->world, file, &target->definitions);
        break;
    case RUBY_TARGET_LOCAL:
        result.text = ruby_lsp_local_markdown(doc, &target->local, target_type(target));
        break;
    case RUBY_TARGET_SELF:
    case RUBY_TARGET_IVAR:
        result.text = variable_hover(doc->world, target);
        break;
    case RUBY_TARGET_REQUIRE:
        if (target->require_path.len) {
            str_push(&result.text, '`');
            str_append(&result.text, str_view(&target->require_path));
            str_push(&result.text, '`');
        } else {
            result.text = str_from(SV_LIT("*not found on the load path*"));
        }
        break;
    }
    result.found = true;
    return result;
}

static void add_location(RubyNavigationLocations *out, StrView path, StrView current, RubySourceRange range) {
    if (sv_eq(path, current)) path = (StrView){0};
    for (size_t i = 0; i < out->len; ++i) {
        const RubyNavigationLocation *item = &out->items[i];
        if (range.line == item->range.line && range.col == item->range.col && sv_eq(path, item->path)) return;
    }
    RubyNavigationLocation location = {path, range};
    array_push(out, location);
}

static TSNode first_ivar_assignment(StrView source, TSNode node, StrView name) {
    if (is(node, "assignment")) {
        TSNode left = ts_node_child_by_field_name(node, "left", 4);
        if (is(left, "instance_variable")) {
            uint32_t start = ts_node_start_byte(left), end = ts_node_end_byte(left);
            if (sv_eq(name, sv_sub(source, start, end - start))) return left;
        }
    }
    uint32_t count = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < count; ++i) {
        TSNode result = first_ivar_assignment(source, ts_node_named_child(node, i), name);
        if (!ts_node_is_null(result)) return result;
    }
    return (TSNode){0};
}

RubyNavigationLocations ruby_navigation_definitions(const RubyInferOps *doc, StrView file, const RubyTarget *target) {
    RubyNavigationLocations result = {0};
    switch (target->kind) {
    case RUBY_TARGET_METHOD:
    case RUBY_TARGET_CONSTANT:
    case RUBY_TARGET_IVAR:
        for (size_t i = 0; i < target->definitions.len; ++i) {
            const RubyWorldSymbol *symbol = ruby_world_symbol(doc->world, target->definitions.items[i]);
            if (symbol && !symbol->builtin) add_location(&result, symbol->path, file, symbol->selection);
        }
        if (target->kind == RUBY_TARGET_IVAR && !result.len) {
            for (TSNode node = target->node; !ts_node_is_null(node); node = ts_node_parent(node)) {
                if (!is(node, "class") && !is(node, "module")) continue;
                TSNode first = first_ivar_assignment(doc->source, node, target->name);
                if (!ts_node_is_null(first)) add_location(&result, file, file, ruby_navigation_range(first));
                break;
            }
        }
        break;
    case RUBY_TARGET_LOCAL:
        add_location(&result, file, file, ruby_navigation_range(target->local.definition));
        break;
    case RUBY_TARGET_REQUIRE:
        if (target->require_path.len) {
            add_location(&result, str_view(&target->require_path), file, (RubySourceRange){0});
        }
        break;
    case RUBY_TARGET_SELF:
    case RUBY_TARGET_NONE:
        break;
    }
    return result;
}

void ruby_navigation_locations_free(RubyNavigationLocations *locations) { array_free(locations); }

RubyOccurrences ruby_navigation_references(const RubyInferOps *doc, const RubyTarget *target) {
    if (target->kind == RUBY_TARGET_NONE) return (RubyOccurrences){0};
    if (target->kind == RUBY_TARGET_LOCAL) {
        return ruby_lsp_local_occurrences(doc->source, doc->root, &target->local);
    }
    return ruby_lsp_word_occurrences(doc->source, doc->root, target->node);
}

RubyRenameRanges ruby_navigation_rename(const RubyInferOps *doc, const RubyTarget *target, StrView name, Str *error) {
    RubyRenameRanges ranges = {0};
    if (target->kind != RUBY_TARGET_LOCAL) {
        str_set(error, SV_LIT("only local variables and parameters can be renamed"));
        return ranges;
    }
    if (!ruby_lsp_valid_local_name(name)) {
        str_set(error, SV_LIT("`"));
        str_append(error, name);
        str_append_cstr(error, "` is not a valid local variable name");
        return ranges;
    }
    RubyOccurrences occurrences = ruby_navigation_references(doc, target);
    for (size_t i = 0; i < occurrences.len; ++i) {
        TSNode node = occurrences.items[i].node;
        if (is(ts_node_parent(node), "keyword_parameter")) {
            str_set(error, SV_LIT("keyword parameters are part of the method's interface; rename them by hand"));
            array_free(&ranges);
            break;
        }
        array_push(&ranges, ruby_navigation_range(node));
    }
    ruby_lsp_occurrences_free(&occurrences);
    return ranges;
}

void ruby_navigation_rename_free(RubyRenameRanges *ranges) { array_free(ranges); }
