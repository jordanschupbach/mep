#include "ruby_lsp_world.h"

#include "base/map.h"
#include "base/mem.h"

#include <stdlib.h>
#include <string.h>

typedef ARRAY(RubyWorldSymbol *) Symbols;

struct RubyWorld {
    StrMap paths, namespaces, constants, members;
    StrMap methods, singleton_methods;
    Symbols top_level, symbols;
    IntMap symbols_by_definition;
};

RubyWorld *ruby_world_new(void) {
    RubyWorld *world = xcalloc(1, sizeof(*world));
    intmap_init(&world->symbols_by_definition, sizeof(RubyWorldSymbol *));
    strmap_init(&world->paths, sizeof(bool));
    strmap_init(&world->namespaces, sizeof(Symbols));
    strmap_init(&world->constants, sizeof(Symbols));
    strmap_init(&world->members, sizeof(Symbols));
    strmap_init(&world->methods, sizeof(StrMap));
    strmap_init(&world->singleton_methods, sizeof(StrMap));
    return world;
}

static void free_groups(StrMap *groups) {
    for (size_t i = 0; i < strmap_len(groups); ++i) {
        Symbols *symbols = strmap_value_at(groups, i);
        array_free(symbols);
    }
    strmap_free(groups);
}

static void free_methods(StrMap *owners) {
    for (size_t i = 0; i < strmap_len(owners); ++i) free_groups(strmap_value_at(owners, i));
    strmap_free(owners);
}

void ruby_world_free(RubyWorld *world) {
    if (!world) return;
    intmap_free(&world->symbols_by_definition);
    strmap_free(&world->paths);
    free_groups(&world->namespaces);
    free_groups(&world->constants);
    free_groups(&world->members);
    free_methods(&world->methods);
    free_methods(&world->singleton_methods);
    array_free(&world->top_level);
    for (size_t i = 0; i < world->symbols.len; ++i) {
        RubyWorldSymbol *symbol = world->symbols.items[i];
        free((void *)symbol->nesting);
        free((void *)symbol->includes);
        free((void *)symbol->extends);
        free((void *)symbol->params);
        free(symbol);
    }
    array_free(&world->symbols);
    free(world);
}

bool ruby_world_add_file(RubyWorld *world, StrView path) {
    if (!path.len) return true;
    bool added;
    strmap_put(&world->paths, path, &added);
    return added;
}

bool ruby_world_has_file(const RubyWorld *world, StrView path) {
    return strmap_has(&world->paths, path);
}

static StrView *copy_views(const StrView *views, size_t count) {
    if (!count) return NULL;
    size_t bytes = xmul(count, sizeof(*views));
    StrView *result = xmalloc(bytes);
    memcpy(result, views, bytes);
    return result;
}

static void push_symbol(StrMap *groups, StrView name, RubyWorldSymbol *symbol) {
    Symbols *symbols = strmap_put(groups, name, NULL);
    array_push(symbols, symbol);
}

void ruby_world_add_symbol(RubyWorld *world, const RubyWorldSymbol *input) {
    RubyWorldSymbol *symbol = xmalloc(sizeof(*symbol));
    *symbol = *input;
    symbol->nesting = copy_views(input->nesting, input->nesting_count);
    symbol->includes = copy_views(input->includes, input->include_count);
    symbol->extends = copy_views(input->extends, input->extend_count);
    if (input->param_count) {
        size_t bytes = xmul(input->param_count, sizeof(*input->params));
        RubyParamView *params = xmalloc(bytes);
        memcpy(params, input->params, bytes);
        symbol->params = params;
    }
    RubyWorldSymbol **slot = intmap_put(&world->symbols_by_definition, (uint64_t)(uintptr_t)symbol->definition, NULL);
    *slot = symbol;
    array_push(&world->symbols, symbol);
    switch (symbol->kind) {
    case RUBY_DEF_MODULE:
    case RUBY_DEF_CLASS:
        push_symbol(&world->namespaces, symbol->fqn, symbol);
        push_symbol(&world->members, symbol->owner, symbol);
        break;
    case RUBY_DEF_CONSTANT:
        push_symbol(&world->constants, symbol->fqn, symbol);
        push_symbol(&world->members, symbol->owner, symbol);
        break;
    case RUBY_DEF_METHOD:
    case RUBY_DEF_ATTR:
    case RUBY_DEF_ALIAS: {
        StrView owner = symbol->owner.len ? symbol->owner : sv_from_cstr("Object");
        if (!symbol->owner.len && !symbol->singleton && !symbol->builtin) array_push(&world->top_level, symbol);
        StrMap *owners = symbol->singleton ? &world->singleton_methods : &world->methods;
        bool added;
        StrMap *names = strmap_put(owners, owner, &added);
        if (added) strmap_init(names, sizeof(Symbols));
        push_symbol(names, symbol->name, symbol);
        if (symbol->kind == RUBY_DEF_ATTR && !sv_eq_cstr(symbol->attr, "r")) {
            Str writer = str_from(symbol->name);
            str_push(&writer, '=');
            push_symbol(names, str_view(&writer), symbol);
            str_free(&writer);
        }
        break;
    }
    }
}

static void append_matches(RubyWorldMatches *matches, const Symbols *symbols) {
    for (size_t i = 0; symbols && i < symbols->len; ++i) array_push(matches, symbols->items[i]->definition);
}

const RubyWorldSymbol *ruby_world_symbol(const RubyWorld *world, const void *definition) {
    RubyWorldSymbol *const *slot = intmap_get(&world->symbols_by_definition, (uint64_t)(uintptr_t)definition);
    return slot ? *slot : NULL;
}

const RubyWorldSymbol *ruby_world_method_at(const RubyWorld *world, const void *file, TSPoint start) {
    for (size_t i = 0; i < world->symbols.len; ++i) {
        const RubyWorldSymbol *symbol = world->symbols.items[i];
        if (symbol->file == file && symbol->kind == RUBY_DEF_METHOD &&
            symbol->line == start.row && symbol->column == start.column) return symbol;
    }
    return NULL;
}

const RubyWorldSymbol *ruby_world_method_selection(const RubyWorld *world, const void *file, TSPoint start) {
    for (size_t i = 0; i < world->symbols.len; ++i) {
        const RubyWorldSymbol *symbol = world->symbols.items[i];
        if (symbol->file == file && symbol->kind == RUBY_DEF_METHOD &&
            symbol->selection_line == start.row && symbol->selection_column == start.column) return symbol;
    }
    return NULL;
}

size_t ruby_world_symbol_count(const RubyWorld *world) { return world->symbols.len; }

const RubyWorldSymbol *ruby_world_symbol_at(const RubyWorld *world, size_t index) {
    return world->symbols.items[index];
}

bool ruby_world_has_namespace(const RubyWorld *world, StrView name) {
    return strmap_has(&world->namespaces, name);
}

RubyWorldMatches ruby_world_group(const RubyWorld *world, RubyWorldGroup group, StrView name) {
    const Symbols *symbols = NULL;
    switch (group) {
    case RUBY_WORLD_NAMESPACES: symbols = strmap_get(&world->namespaces, name); break;
    case RUBY_WORLD_CONSTANTS: symbols = strmap_get(&world->constants, name); break;
    case RUBY_WORLD_MEMBERS: symbols = strmap_get(&world->members, name); break;
    case RUBY_WORLD_TOP_LEVEL: symbols = &world->top_level; break;
    }
    RubyWorldMatches matches = {0};
    append_matches(&matches, symbols);
    return matches;
}

static bool known(const RubyWorld *world, StrView name) {
    return ruby_world_has_namespace(world, name) || strmap_has(&world->constants, name);
}

static Str scoped_name(StrView scope, StrView name) {
    Str result = str_from(scope);
    str_append_cstr(&result, "::");
    str_append(&result, name);
    return result;
}

typedef struct Scope {
    const StrView *items;
    size_t count;
    const StrView *inner;
} Scope;

typedef struct {
    const RubyWorld *world;
    StrMap resolving;
} Lookup;

static Str resolve(Lookup *lookup, StrView name, Scope scope);
static StrList ancestors(Lookup *lookup, StrView name, bool singleton);

static Str resolve(Lookup *lookup, StrView name, Scope scope) {
    if (!name.len) return (Str){0};
    const RubyWorld *world = lookup->world;
    if (sv_starts_with(name, sv_from_cstr("::"))) {
        StrView global = sv_tail(name, 2);
        return known(world, global) ? str_from(global) : (Str){0};
    }
    size_t levels = scope.count + (scope.inner ? 1u : 0u);
    for (size_t i = levels; i > 0; --i) {
        StrView ns = i > scope.count ? *scope.inner : scope.items[i - 1];
        Str candidate = scoped_name(ns, name);
        if (known(world, str_view(&candidate))) return candidate;
        str_free(&candidate);
    }
    if (known(world, name)) return str_from(name);
    if (!levels) return (Str){0};
    StrView inside = scope.inner ? *scope.inner : scope.items[scope.count - 1];
    bool added;
    strmap_put(&lookup->resolving, inside, &added);
    if (!added) return (Str){0};
    StrList chain = ancestors(lookup, inside, false);
    Str result = {0};
    for (size_t i = 0; i < chain.len; ++i) {
        Str candidate = scoped_name(str_view(&chain.items[i]), name);
        if (known(world, str_view(&candidate))) {
            result = candidate;
            break;
        }
        str_free(&candidate);
    }
    strlist_free(&chain);
    strmap_remove(&lookup->resolving, inside, NULL);
    return result;
}

static void collect(Lookup *lookup, StrView name, bool singleton, StrMap *seen, StrList *order) {
    bool added;
    strmap_put(seen, name, &added);
    if (!added) return;
    strlist_push(order, name);
    const Symbols *defs = strmap_get(&lookup->world->namespaces, name);
    if (!defs) return;
    if (!singleton) {
        for (size_t i = defs->len; i > 0; --i) {
            const RubyWorldSymbol *def = defs->items[i - 1];
            for (size_t j = def->include_count; j > 0; --j) {
                Str mixed = resolve(lookup, def->includes[j - 1], (Scope){def->nesting, def->nesting_count, &name});
                if (mixed.len) collect(lookup, str_view(&mixed), false, seen, order);
                str_free(&mixed);
            }
        }
    }
    bool klass = false;
    const RubyWorldSymbol *superclass = NULL;
    for (size_t i = 0; i < defs->len; ++i) {
        const RubyWorldSymbol *def = defs->items[i];
        if (def->kind == RUBY_DEF_CLASS) klass = true;
        if (!superclass && def->superclass.len) superclass = def;
    }
    if (!klass) return;
    Str parent = {0};
    if (superclass) {
        parent = resolve(lookup, superclass->superclass, (Scope){superclass->nesting, superclass->nesting_count, NULL});
    }
    if (parent.len) {
        collect(lookup, str_view(&parent), singleton, seen, order);
    } else if (!sv_eq_cstr(name, "Object") && !sv_eq_cstr(name, "BasicObject")) {
        collect(lookup, sv_from_cstr("Object"), singleton, seen, order);
    }
    str_free(&parent);
}

static StrList ancestors(Lookup *lookup, StrView name, bool singleton) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    StrList order = {0};
    collect(lookup, name, singleton, &seen, &order);
    strmap_free(&seen);
    return order;
}

Str ruby_world_resolve(const RubyWorld *world, StrView name, const StrView *nesting, size_t count) {
    Lookup lookup = {.world = world};
    strmap_init(&lookup.resolving, sizeof(bool));
    Str result = resolve(&lookup, name, (Scope){nesting, count, NULL});
    strmap_free(&lookup.resolving);
    return result;
}

StrList ruby_world_ancestors(const RubyWorld *world, StrView name) {
    Lookup lookup = {.world = world};
    strmap_init(&lookup.resolving, sizeof(bool));
    StrList order = ancestors(&lookup, name, false);
    strmap_free(&lookup.resolving);
    return order;
}

typedef struct {
    const StrView *name;
    StrMap seen;
    RubyWorldMatches matches;
} MethodQuery;

static bool take_methods(MethodQuery *query, const StrMap *owners, StrView owner) {
    const StrMap *methods = strmap_get(owners, owner);
    if (!methods) return false;
    if (query->name) {
        append_matches(&query->matches, strmap_get(methods, *query->name));
        return query->matches.len > 0;
    }
    size_t *order = strmap_sorted_order(methods);
    for (size_t i = 0; i < strmap_len(methods); ++i) {
        const Symbols *symbols = strmap_value_at(methods, order[i]);
        if (!symbols->len) continue;
        bool added;
        strmap_put(&query->seen, strmap_key_at(methods, order[i]), &added);
        if (added) array_push(&query->matches, symbols->items[0]->definition);
    }
    free(order);
    return false;
}

static bool instance_methods(Lookup *lookup, MethodQuery *query, StrView owner) {
    StrList order = ancestors(lookup, owner, false);
    bool found = false;
    for (size_t i = 0; i < order.len && !found; ++i) {
        found = take_methods(query, &lookup->world->methods, str_view(&order.items[i]));
    }
    strlist_free(&order);
    return found;
}

static bool extended_methods(Lookup *lookup, MethodQuery *query, StrView owner) {
    const Symbols *defs = strmap_get(&lookup->world->namespaces, owner);
    for (size_t i = 0; defs && i < defs->len; ++i) {
        const RubyWorldSymbol *def = defs->items[i];
        for (size_t j = 0; j < def->extend_count; ++j) {
            StrView raw = def->extends[j];
            if (sv_eq_cstr(raw, "self")) {
                if (instance_methods(lookup, query, owner)) return true;
                continue;
            }
            Str name = resolve(lookup, raw, (Scope){def->nesting, def->nesting_count, &owner});
            bool found = name.len && instance_methods(lookup, query, str_view(&name));
            str_free(&name);
            if (found) return true;
        }
    }
    return false;
}

static bool is_module(const RubyWorld *world, StrView owner) {
    const Symbols *defs = strmap_get(&world->namespaces, owner);
    if (!defs || !defs->len) return false;
    for (size_t i = 0; i < defs->len; ++i) {
        if (defs->items[i]->kind == RUBY_DEF_CLASS) return false;
    }
    return true;
}

RubyWorldMatches ruby_world_methods(const RubyWorld *world, StrView owner, bool singleton, const StrView *name) {
    Lookup lookup = {.world = world};
    strmap_init(&lookup.resolving, sizeof(bool));
    MethodQuery query = {.name = name};
    strmap_init(&query.seen, sizeof(bool));
    if (!singleton) {
        instance_methods(&lookup, &query, owner.len ? owner : sv_from_cstr("Object"));
    } else {
        StrList order = ancestors(&lookup, owner, true);
        bool found = false;
        for (size_t i = 0; i < order.len && !found; ++i) {
            StrView candidate = str_view(&order.items[i]);
            found = take_methods(&query, &world->singleton_methods, candidate) ||
                    extended_methods(&lookup, &query, candidate);
        }
        strlist_free(&order);
        if (!found) instance_methods(&lookup, &query, sv_from_cstr(is_module(world, owner) ? "Module" : "Class"));
    }
    strmap_free(&query.seen);
    strmap_free(&lookup.resolving);
    return query.matches;
}

void ruby_world_matches_free(RubyWorldMatches *matches) {
    array_free(matches);
}

RubyWorldMatches ruby_world_methods_named(const RubyWorld *world, StrView name) {
    RubyWorldMatches matches = {0};
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    Str owner = {0};
    for (size_t i = 0; i < world->symbols.len; ++i) {
        const RubyWorldSymbol *symbol = world->symbols.items[i];
        if (symbol->builtin_file || !sv_eq(symbol->name, name) ||
            (symbol->kind != RUBY_DEF_METHOD && symbol->kind != RUBY_DEF_ATTR && symbol->kind != RUBY_DEF_ALIAS)) continue;
        str_set(&owner, symbol->owner);
        str_push(&owner, symbol->singleton ? '.' : '#');
        bool added;
        strmap_put(&seen, str_view(&owner), &added);
        if (added) array_push(&matches, symbol->definition);
    }
    str_free(&owner);
    strmap_free(&seen);
    return matches;
}

RubyWorldMatches ruby_world_public_methods(const RubyWorld *world) {
    RubyWorldMatches matches = {0};
    for (size_t i = 0; i < world->symbols.len; ++i) {
        const RubyWorldSymbol *symbol = world->symbols.items[i];
        if (!symbol->builtin_file && symbol->owner.len && !sv_eq_cstr(symbol->visibility, "private") &&
            !sv_eq_cstr(symbol->name, "initialize") &&
            (symbol->kind == RUBY_DEF_METHOD || symbol->kind == RUBY_DEF_ATTR || symbol->kind == RUBY_DEF_ALIAS)) {
            array_push(&matches, symbol->definition);
        }
    }
    return matches;
}
