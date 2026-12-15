#include "ruby_lsp_outline.h"

#include "base/map.h"

#include <stdlib.h>

typedef struct { const RubyOutlineDefinition *def; size_t order; } OutlineEntry;
typedef ARRAY(OutlineEntry) Entries;

static int compare_entry(const void *left, const void *right) {
    const OutlineEntry *a = left, *b = right;
    RubySourceRange x = a->def->range, y = b->def->range;
    if (x.line != y.line) return x.line < y.line ? -1 : 1;
    if (x.col != y.col) return x.col < y.col ? -1 : 1;
    return (a->order > b->order) - (a->order < b->order);
}

static bool before_or_at(int a_line, int a_col, int b_line, int b_col) {
    return a_line < b_line || (a_line == b_line && a_col <= b_col);
}

static bool inside(RubySourceRange inner, RubySourceRange outer) {
    return before_or_at(outer.line, outer.col, inner.line, inner.col) &&
           before_or_at(inner.end_line, inner.end_col, outer.end_line, outer.end_col);
}

enum { SYMBOL_MODULE = 2, SYMBOL_CLASS = 5, SYMBOL_METHOD = 6, SYMBOL_PROPERTY = 7,
       SYMBOL_FUNCTION = 12, SYMBOL_CONSTANT = 14 };

static RubyOutlineSymbol outline_symbol(const RubyOutlineDefinition *def) {
    RubyOutlineSymbol result = {.range = def->range, .selection = def->selection, .parent = -1};
    if (def->singleton && (def->kind == RUBY_DEF_ALIAS || def->kind == RUBY_DEF_METHOD)) {
        str_append_cstr(&result.name, "self.");
    }
    str_append(&result.name, def->name);
    switch (def->kind) {
    case RUBY_DEF_MODULE: result.kind = SYMBOL_MODULE; break;
    case RUBY_DEF_CLASS:
        result.kind = SYMBOL_CLASS;
        if (def->superclass.len) {
            str_append_cstr(&result.detail, "< ");
            str_append(&result.detail, def->superclass);
        }
        break;
    case RUBY_DEF_METHOD:
    case RUBY_DEF_ALIAS:
        result.kind = def->owner.len ? SYMBOL_METHOD : SYMBOL_FUNCTION;
        if (def->kind == RUBY_DEF_ALIAS) {
            str_append_cstr(&result.detail, "alias of ");
            str_append(&result.detail, def->alias_of);
        } else {
            str_append(&result.detail, def->parameters);
        }
        break;
    case RUBY_DEF_ATTR:
        result.kind = SYMBOL_PROPERTY;
        str_append_cstr(&result.detail, sv_eq_cstr(def->attr, "rw") ? "attr_accessor" :
                        sv_eq_cstr(def->attr, "w") ? "attr_writer" : "attr_reader");
        break;
    case RUBY_DEF_CONSTANT:
        result.kind = SYMBOL_CONSTANT;
        str_append(&result.detail, def->value);
        break;
    }
    return result;
}

RubyOutline ruby_lsp_outline(const RubyOutlineDefinition *definitions, size_t count) {
    Entries unique = {0};
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    Str key = {0};
    for (size_t i = 0; i < count; ++i) {
        const RubyOutlineDefinition *def = &definitions[i];
        str_clear(&key);
        str_appendf(&key, "%d:%d:%d:", def->selection.line, def->selection.col, (int)def->kind);
        str_append(&key, def->name);
        bool added;
        strmap_put(&seen, str_view(&key), &added);
        if (added) {
            OutlineEntry entry = {def, i};
            array_push(&unique, entry);
        }
    }
    str_free(&key);
    strmap_free(&seen);
    if (unique.len > 1) qsort(unique.items, unique.len, sizeof(*unique.items), compare_entry);

    RubyOutline outline = {0};
    ARRAY(size_t) parents = {0};
    for (size_t i = 0; i < unique.len; ++i) {
        const RubyOutlineDefinition *def = unique.items[i].def;
        RubyOutlineSymbol symbol = outline_symbol(def);
        while (parents.len && !inside(def->range, outline.items[parents.items[parents.len - 1]].range)) {
            --parents.len;
        }
        if (parents.len) symbol.parent = (int)parents.items[parents.len - 1];
        if (def->kind == RUBY_DEF_MODULE || def->kind == RUBY_DEF_CLASS) array_push(&parents, outline.len);
        array_push(&outline, symbol);
    }
    array_free(&unique);
    array_free(&parents);
    return outline;
}

void ruby_lsp_outline_free(RubyOutline *outline) {
    for (size_t i = 0; i < outline->len; ++i) {
        str_free(&outline->items[i].name);
        str_free(&outline->items[i].detail);
    }
    array_free(outline);
}
