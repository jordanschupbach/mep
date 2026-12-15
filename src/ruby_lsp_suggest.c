#include "ruby_lsp_suggest.h"

#include "base/map.h"
#include "ruby_lsp_cursor.h"
#include "ruby_lsp_markdown.h"
#include "ruby_lsp_vocab.h"

#include <ctype.h>

enum { COMPLETION_TEXT = 1, COMPLETION_METHOD = 2, COMPLETION_FUNCTION = 3, COMPLETION_FIELD = 5,
       COMPLETION_VARIABLE = 6, COMPLETION_CLASS = 7, COMPLETION_MODULE = 9, COMPLETION_PROPERTY = 10,
       COMPLETION_KEYWORD = 14, COMPLETION_CONSTANT = 21 };

typedef struct {
    const RubyInferOps *doc;
    StrView file, prefix;
    size_t start, end;
    StrMap seen;
    RubySuggestions result;
} Suggestions;

static int symbol_kind(const RubyWorldSymbol *symbol) {
    switch (symbol->kind) {
    case RUBY_DEF_MODULE: return COMPLETION_MODULE;
    case RUBY_DEF_CLASS: return COMPLETION_CLASS;
    case RUBY_DEF_CONSTANT: return COMPLETION_CONSTANT;
    case RUBY_DEF_ATTR: return COMPLETION_PROPERTY;
    case RUBY_DEF_METHOD:
    case RUBY_DEF_ALIAS: return !symbol->owner.len && !symbol->builtin ? COMPLETION_FUNCTION : COMPLETION_METHOD;
    }
    return COMPLETION_TEXT;
}

static bool eligible(Suggestions *suggestions, StrView label) {
    if (!sv_starts_with(label, suggestions->prefix)) return false;
    bool fresh;
    strmap_put(&suggestions->seen, label, &fresh);
    return fresh;
}

static void add_item(Suggestions *suggestions, StrView name, int kind, Str detail, Str documentation) {
    RubySuggestion item = {str_from(name), detail, documentation, kind,
                           (int)suggestions->start, (int)suggestions->end};
    array_push(&suggestions->result, item);
}

static void add_symbol(Suggestions *suggestions, const RubyWorldSymbol *symbol, StrView alias) {
    if (!symbol) return;
    StrView label = alias.len ? alias : symbol->name;
    if (!eligible(suggestions, label)) return;
    RubyDocSymbol doc = ruby_lsp_doc_symbol(symbol);
    add_item(suggestions, label, symbol_kind(symbol), ruby_lsp_definition_detail(&doc, alias),
             ruby_lsp_definition_markdown(&doc, suggestions->file, alias));
}

typedef enum { ALL_SYMBOLS, QUALIFIED_METHODS, DOT_METHODS, SELF_DOT_METHODS, BARE_METHODS, OBJECT_METHODS } Filter;

static bool method_identifier(StrView name) {
    if (!name.len) return false;
    unsigned char ch = (unsigned char)name.ptr[0];
    return isalnum(ch) || ch == '_' || ch >= 0x80;
}

static bool passes(const RubyWorldSymbol *symbol, Filter filter) {
    switch (filter) {
    case ALL_SYMBOLS: return true;
    case QUALIFIED_METHODS: return !symbol->builtin && !sv_eq_cstr(symbol->visibility, "private");
    case DOT_METHODS:
        if (sv_eq_cstr(symbol->visibility, "private")) return false;
        /* Continue with the same identifier checks as self. */
        return !sv_eq_cstr(symbol->name, "initialize") && method_identifier(symbol->name);
    case SELF_DOT_METHODS: return !sv_eq_cstr(symbol->name, "initialize") && method_identifier(symbol->name);
    case BARE_METHODS:
        if (sv_eq_cstr(symbol->name, "initialize")) return false;
        return method_identifier(symbol->name) && !sv_ends_with(symbol->name, SV_LIT("="));
    case OBJECT_METHODS: return method_identifier(symbol->name) && !sv_ends_with(symbol->name, SV_LIT("="));
    }
    return false;
}

static void add_matches(Suggestions *suggestions, RubyWorldMatches matches, Filter filter) {
    for (size_t i = 0; i < matches.len; ++i) {
        const RubyWorldSymbol *symbol = ruby_world_symbol(suggestions->doc->world, matches.items[i]);
        if (symbol && passes(symbol, filter)) add_symbol(suggestions, symbol, (StrView){0});
    }
    ruby_world_matches_free(&matches);
}

static RubyTypeName type_view(const RubyInferredType *type) {
    return (RubyTypeName){str_view(&type->name), str_view(&type->element), type->meta};
}

static void ivars(Suggestions *suggestions, StrView line, uint32_t offset) {
    size_t start = suggestions->start - 1;
    if (start && line.ptr[start - 1] == '@') --start;
    suggestions->start = start;
    const RubyInferOps *doc = suggestions->doc;
    StrView typed = sv_sub(line, start, suggestions->end - start);
    StrList names = ruby_infer_ivar_candidates(doc->source, doc->root, offset, typed);
    for (size_t i = 0; i < names.len; ++i) {
        StrView name = str_view(&names.items[i]);
        RubyInferredType type = ruby_infer_ivar(doc, name, offset, 0);
        add_item(suggestions, name, COMPLETION_FIELD, ruby_type_label(type_view(&type)), (Str){0});
        ruby_inferred_type_free(&type);
    }
    strlist_free(&names);
}

static void receiver_methods(Suggestions *suggestions, StrView line, uint32_t offset) {
    size_t dot = suggestions->start - 1;
    if (dot && line.ptr[dot - 1] == '&') --dot;
    StrView receiver = ruby_lsp_receiver_text(line, dot);
    if (!receiver.len) return;
    const RubyInferOps *doc = suggestions->doc;
    RubyInferredType type = {0};
    bool self = sv_eq_cstr(receiver, "self");
    if (self) {
        type = ruby_infer_self(doc, offset);
    } else {
        TSTree *tree = ruby_lsp_parse_tree(receiver);
        if (tree) {
            TSNode root = ts_tree_root_node(tree);
            if (ts_node_named_child_count(root) == 1) {
                TSNode node = ts_node_named_child(root, 0);
                if (!ts_node_has_error(node)) type = ruby_infer_expression(doc, receiver, node, offset, 0);
            }
            ts_tree_delete(tree);
        }
    }
    if (type.name.len) {
        if (type.meta) {
            RubyWorldMatches init = ruby_infer_lookup(doc->world, type_view(&type), SV_LIT("new"));
            const RubyWorldSymbol *symbol = init.len ? ruby_world_symbol(doc->world, init.items[0]) : NULL;
            if (symbol) add_symbol(suggestions, symbol, sv_eq_cstr(symbol->name, "initialize") ? SV_LIT("new") : (StrView){0});
            ruby_world_matches_free(&init);
        }
        add_matches(suggestions, ruby_world_methods(doc->world, str_view(&type.name), type.meta, NULL),
                    self ? SELF_DOT_METHODS : DOT_METHODS);
    } else {
        add_matches(suggestions, ruby_world_public_methods(doc->world), ALL_SYMBOLS);
    }
    ruby_inferred_type_free(&type);
}

static void qualified_members(Suggestions *suggestions, StrView line, uint32_t offset) {
    StrView receiver = ruby_lsp_receiver_text(line, suggestions->start - 2);
    const RubyInferOps *doc = suggestions->doc;
    Str name = {0};
    if (receiver.len) {
        RubyCursorContext scope = ruby_lsp_cursor_context(doc->source, doc->root, offset);
        ARRAY(StrView) views = {0};
        for (size_t i = 0; i < scope.nesting.len; ++i) array_push(&views, str_view(&scope.nesting.items[i]));
        name = ruby_world_resolve(doc->world, receiver, views.items, views.len);
        array_free(&views);
        strlist_free(&scope.nesting);
    }
    if (!receiver.len || name.len) {
        add_matches(suggestions, ruby_world_group(doc->world, RUBY_WORLD_MEMBERS, str_view(&name)), ALL_SYMBOLS);
        if (name.len) {
            add_matches(suggestions, ruby_world_methods(doc->world, str_view(&name), true, NULL), QUALIFIED_METHODS);
        }
    }
    str_free(&name);
}

static void bare_words(Suggestions *suggestions, uint32_t offset) {
    const RubyInferOps *doc = suggestions->doc;
    RubyLocals locals = ruby_lsp_locals(doc->source, doc->root, offset);
    uint32_t word_start = offset - (uint32_t)(suggestions->end - suggestions->start);
    for (size_t i = locals.len; i > 0; --i) {
        const RubyLocal *local = &locals.items[i - 1];
        if (ts_node_start_byte(local->definition) == word_start || !eligible(suggestions, local->name)) continue;
        RubyInferredType type = ruby_infer_local_type(doc, local, offset, 0);
        add_item(suggestions, local->name, COMPLETION_VARIABLE, ruby_type_label(type_view(&type)),
                 ruby_lsp_local_markdown(doc, local, type_view(&type)));
        ruby_inferred_type_free(&type);
    }
    ruby_lsp_locals_free(&locals);
    RubyCursorContext scope = ruby_lsp_cursor_context(doc->source, doc->root, offset);
    StrView self = scope.nesting.len ? str_view(&scope.nesting.items[scope.nesting.len - 1]) : SV_LIT("Object");
    add_matches(suggestions, ruby_world_methods(doc->world, self, scope.self_meta, NULL), BARE_METHODS);
    add_matches(suggestions, ruby_world_group(doc->world, RUBY_WORLD_TOP_LEVEL, (StrView){0}), ALL_SYMBOLS);
    add_matches(suggestions, ruby_world_methods(doc->world, SV_LIT("Object"), false, NULL), OBJECT_METHODS);
    for (size_t i = scope.nesting.len + 1; i > 0; --i) {
        StrView name = i > 1 ? str_view(&scope.nesting.items[i - 2]) : (StrView){0};
        add_matches(suggestions, ruby_world_group(doc->world, RUBY_WORLD_MEMBERS, name), ALL_SYMBOLS);
    }
    strlist_free(&scope.nesting);
    size_t count;
    const char *const *keywords = ruby_lsp_keywords(&count);
    for (size_t i = 0; i < count; ++i) {
        StrView name = sv_from_cstr(keywords[i]);
        if (eligible(suggestions, name)) {
            add_item(suggestions, name, COMPLETION_KEYWORD, str_from(SV_LIT("keyword")), (Str){0});
        }
    }
}

RubySuggestions ruby_lsp_suggest(const RubyInferOps *doc, StrView line, size_t cursor, uint32_t offset,
                                StrView file, const StrView *extra, size_t extra_count) {
    if (cursor > line.len) cursor = line.len;
    size_t start = ruby_completion_word_start(line, cursor);
    Suggestions suggestions = {.doc = doc, .file = file, .prefix = sv_sub(line, start, cursor - start),
                               .start = start, .end = cursor};
    strmap_init(&suggestions.seen, sizeof(bool));
    RubyRequireCompletion paths = ruby_completion_require(line, cursor, file, extra, extra_count);
    if (paths.found) {
        suggestions.start = paths.start;
        for (size_t i = 0; i < paths.names.len; ++i) {
            StrView name = str_view(&paths.names.items[i]);
            int kind = sv_ends_with(name, SV_LIT("/")) ? COMPLETION_MODULE : COMPLETION_TEXT;
            add_item(&suggestions, name, kind, str_from(sv_from_cstr(paths.relative ? "relative file" : "library")), (Str){0});
        }
    } else {
        char before = start ? line.ptr[start - 1] : '\0';
        if (before == '@') {
            ivars(&suggestions, line, offset);
        } else if (before == '.' && !(start >= 2 && line.ptr[start - 2] == '.')) {
            receiver_methods(&suggestions, line, offset);
        } else if (before == ':' && start >= 2 && line.ptr[start - 2] == ':') {
            qualified_members(&suggestions, line, offset);
        } else if (before != ':' && before != '$') {
            bare_words(&suggestions, offset);
        }
    }
    strlist_free(&paths.names);
    strmap_free(&suggestions.seen);
    return suggestions.result;
}

void ruby_lsp_suggestions_free(RubySuggestions *suggestions) {
    for (size_t i = 0; i < suggestions->len; ++i) {
        RubySuggestion *item = &suggestions->items[i];
        str_free(&item->label);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(suggestions);
}
