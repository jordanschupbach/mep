#include "ruby_lsp_markdown.h"

#include "base/map.h"

#include <ctype.h>

static Str render(const RubyWorldSymbol *symbol, StrView file, StrView alias) {
    RubyDocSymbol view = ruby_lsp_doc_symbol(symbol);
    return ruby_lsp_definition_markdown(&view, file, alias);
}

static Str method_docs(const RubyWorld *world, StrView file, StrView owner, StrView name, bool singleton) {
    Str resolved = ruby_world_resolve(world, owner, NULL, 0);
    RubyTypeName receiver = {.name = resolved.len ? str_view(&resolved) : owner, .meta = singleton};
    RubyWorldMatches matches = ruby_infer_lookup(world, receiver, name);
    if (!matches.len) {
        ruby_world_matches_free(&matches);
        receiver.meta = !singleton;
        matches = ruby_infer_lookup(world, receiver, name);
    }
    Str result = {0};
    if (matches.len) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, matches.items[0]);
        if (symbol) {
            StrView alias = singleton && sv_eq_cstr(name, "new") && sv_eq_cstr(symbol->name, "initialize") ?
                            SV_LIT("new") : (StrView){0};
            result = render(symbol, file, alias);
        }
    }
    ruby_world_matches_free(&matches);
    str_free(&resolved);
    return result;
}

static void append_namespace_methods(Str *out, const RubyWorld *world, StrView owner) {
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    Str label = {0};
    size_t count = ruby_world_symbol_count(world);
    for (size_t i = 0; i < count; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol_at(world, i);
        if ((symbol->kind != RUBY_DEF_METHOD && symbol->kind != RUBY_DEF_ATTR) ||
            !sv_eq(symbol->owner, owner) || sv_eq_cstr(symbol->visibility, "private") ||
            sv_eq_cstr(symbol->name, "initialize")) continue;
        str_clear(&label);
        str_push(&label, symbol->singleton ? '.' : '#');
        str_append(&label, symbol->name);
        bool added;
        strmap_put(&seen, str_view(&label), &added);
        if (!added) continue;
        if (strmap_len(&seen) == 1) str_append_cstr(out, "\n\n**Methods**\n");
        str_append_cstr(out, "\n- `");
        str_append(out, str_view(&label));
        str_push(out, '`');
    }
    str_free(&label);
    strmap_free(&seen);
}

static Str namespace_docs(const RubyWorld *world, StrView file, StrView fqn) {
    bool namespace = ruby_world_has_namespace(world, fqn);
    RubyWorldMatches definitions = ruby_world_group(world, namespace ? RUBY_WORLD_NAMESPACES : RUBY_WORLD_CONSTANTS, fqn);
    const RubyWorldSymbol *best = NULL;
    for (size_t i = 0; i < definitions.len; ++i) {
        const RubyWorldSymbol *candidate = ruby_world_symbol(world, definitions.items[i]);
        if (candidate && (!best || (candidate->doc && (!best->doc || ruby_yard_empty(best->doc))))) best = candidate;
    }
    Str result = {0};
    if (best) {
        result = render(best, file, (StrView){0});
        if (namespace) append_namespace_methods(&result, world, fqn);
    }
    ruby_world_matches_free(&definitions);
    return result;
}

static bool append_bare(Str *result, const RubyWorldSymbol *symbol, StrView file, size_t *count) {
    if (!symbol || *count >= 4) return false;
    if (*count) str_append_cstr(result, "\n\n---\n\n");
    Str doc = render(symbol, file, (StrView){0});
    str_append(result, str_view(&doc));
    str_free(&doc);
    ++*count;
    return true;
}

static Str bare_docs(const RubyWorld *world, StrView file, StrView name) {
    RubyWorldMatches top = ruby_world_group(world, RUBY_WORLD_TOP_LEVEL, (StrView){0});
    RubyWorldMatches methods = ruby_world_methods_named(world, name);
    const RubyWorldSymbol *shown[4];
    size_t count = 0;
    Str result = {0};
    for (size_t i = 0; i < top.len && count < 4; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, top.items[i]);
        if (symbol && sv_eq(symbol->name, name)) {
            shown[count] = symbol;
            append_bare(&result, symbol, file, &count);
        }
    }
    for (size_t i = 0; i < methods.len && count < 4; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(world, methods.items[i]);
        bool duplicate = false;
        for (size_t j = 0; j < count; ++j) {
            if (shown[j] == symbol) duplicate = true;
        }
        if (!duplicate && symbol) {
            shown[count] = symbol;
            append_bare(&result, symbol, file, &count);
        }
    }
    ruby_world_matches_free(&top);
    ruby_world_matches_free(&methods);
    if (!count) {
        size_t symbols = ruby_world_symbol_count(world);
        for (size_t i = 0; i < symbols && count < 4; ++i) {
            const RubyWorldSymbol *symbol = ruby_world_symbol_at(world, i);
            if (symbol->builtin_file && symbol->kind == RUBY_DEF_METHOD && sv_eq(symbol->name, name)) {
                append_bare(&result, symbol, file, &count);
            }
        }
    }
    return result;
}

Str ruby_lsp_doc_for(const RubyWorld *world, StrView file, StrView name) {
    name = sv_trim(name);
    if (!name.len) return (Str){0};
    size_t sep = sv_rfind_char(name, '#');
    bool singleton = sep == SV_NPOS;
    if (singleton) sep = sv_rfind_char(name, '.');
    if (sep != SV_NPOS && sep > 0 && sep + 1 < name.len) {
        return method_docs(world, file, sv_sub(name, 0, sep), sv_tail(name, sep + 1), singleton);
    }
    if (!isupper((unsigned char)name.ptr[0]) && !sv_starts_with(name, SV_LIT("::"))) {
        return bare_docs(world, file, name);
    }
    Str fqn = ruby_world_resolve(world, name, NULL, 0);
    if (fqn.len) {
        Str result = namespace_docs(world, file, str_view(&fqn));
        str_free(&fqn);
        return result;
    }
    str_free(&fqn);
    for (size_t i = name.len; i > 1; --i) {
        size_t at = i - 2;
        if (name.ptr[at] != ':' || name.ptr[at + 1] != ':') continue;
        if (at && at + 2 < name.len && islower((unsigned char)name.ptr[at + 2])) {
            return method_docs(world, file, sv_sub(name, 0, at), sv_tail(name, at + 2), true);
        }
        break;
    }
    size_t count = ruby_world_symbol_count(world);
    for (size_t i = 0; i < count; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol_at(world, i);
        if ((symbol->kind == RUBY_DEF_CLASS || symbol->kind == RUBY_DEF_MODULE) && sv_eq(symbol->name, name)) {
            return namespace_docs(world, file, symbol->fqn);
        }
    }
    return (Str){0};
}
