#include "haskell_lsp_complete.h"

#include <ctype.h>

#include <stdlib.h>
#include "haskell_haddock.h"
#include "haskell_lsp_syntax.h"

enum {
    COMPLETION_METHOD = 2, COMPLETION_FUNCTION = 3, COMPLETION_FIELD = 5,
    COMPLETION_VARIABLE = 6, COMPLETION_CLASS = 7, COMPLETION_INTERFACE = 8,
    COMPLETION_MODULE = 9, COMPLETION_KEYWORD = 14, COMPLETION_ENUM_MEMBER = 20,
    COMPLETION_CONSTANT = 21, COMPLETION_STRUCT = 22, COMPLETION_OPERATOR = 24,
    COMPLETION_TYPE_PARAMETER = 25,
};

static const int declaration_kinds[] = {
    [HS_DECL_MODULE] = COMPLETION_MODULE, [HS_DECL_FUNCTION] = COMPLETION_FUNCTION,
    [HS_DECL_DATA] = COMPLETION_STRUCT, [HS_DECL_NEWTYPE] = COMPLETION_STRUCT,
    [HS_DECL_TYPE] = COMPLETION_TYPE_PARAMETER, [HS_DECL_FAMILY] = COMPLETION_TYPE_PARAMETER,
    [HS_DECL_CLASS] = COMPLETION_INTERFACE, [HS_DECL_METHOD] = COMPLETION_METHOD,
    [HS_DECL_INSTANCE] = COMPLETION_CLASS, [HS_DECL_CONSTRUCTOR] = COMPLETION_ENUM_MEMBER,
    [HS_DECL_FIELD] = COMPLETION_FIELD, [HS_DECL_PATTERN] = COMPLETION_CONSTANT,
    [HS_DECL_FOREIGN] = COMPLETION_FUNCTION,
};

static const char *const keywords[] = {
    "module", "where", "import", "qualified", "as", "hiding", "data", "newtype", "type", "family", "class",
    "instance", "deriving", "do", "let", "in", "if", "then", "else", "case", "of", "forall", "infixl", "infixr",
    "infix", "foreign", "pattern", "default", "mdo", "via", "stock", "anyclass",
};

typedef struct CompletionBuilder {
    HaskellLookup lookup;
    HaskellCompletions items;
    StrMap seen;
    StrView prefix;
    int start, end;
} CompletionBuilder;

static bool match_prefix(StrView name, StrView prefix) {
    if (prefix.len > name.len) return false;
    for (size_t i = 0; i < prefix.len; i++) {
        if (tolower((unsigned char)name.ptr[i]) != tolower((unsigned char)prefix.ptr[i])) return false;
    }
    return true;
}

static void add(CompletionBuilder *builder, StrView name, int kind, StrView detail, StrView doc, StrView module) {
    if (builder->items.len >= 2000 || !match_prefix(name, builder->prefix)) return;
    Str key = str_from(name);
    str_push(&key, '\x01');
    str_append(&key, detail);
    bool added;
    strmap_put(&builder->seen, str_view(&key), &added);
    str_free(&key);
    if (!added) return;
    HaskellCompletion item = {
        .label = str_from(name), .kind = kind, .detail = str_from(detail),
        .start = builder->start, .end = builder->end,
    };
    if (doc.len) item.documentation = haskell_haddock_markdown(doc);
    if (module.len) {
        if (item.documentation.len) str_append_cstr(&item.documentation, "\n\n");
        str_push(&item.documentation, '*');
        str_append(&item.documentation, module);
        str_push(&item.documentation, '*');
    }
    array_push(&builder->items, item);
}

static void add_decl(CompletionBuilder *builder, const HaskellFileDecls *file, const HaskellDecl *decl) {
    if (decl->kind == HS_DECL_MODULE || decl->kind == HS_DECL_INSTANCE) return;
    int kind = declaration_kinds[decl->kind];
    if (kind == COMPLETION_FUNCTION && decl->name.len && !haskell_id_start((unsigned char)decl->name.ptr[0])) {
        kind = COMPLETION_OPERATOR;
    }
    add(builder, str_view(&decl->name), kind, str_view(&decl->signature), str_view(&decl->doc), file->module);
}

static int std_kind(StrView kind) {
    if (sv_eq_cstr(kind, "class")) return COMPLETION_INTERFACE;
    if (sv_eq_cstr(kind, "data")) return COMPLETION_STRUCT;
    if (sv_eq_cstr(kind, "type")) return COMPLETION_TYPE_PARAMETER;
    if (sv_eq_cstr(kind, "constructor")) return COMPLETION_ENUM_MEMBER;
    if (sv_eq_cstr(kind, "method")) return COMPLETION_METHOD;
    return COMPLETION_FUNCTION;
}

static void add_std(CompletionBuilder *builder, const HaskellStdEntry *entry) {
    if (!haskell_id_start((unsigned char)entry->name[0])) return;
    add(builder, sv_from_cstr(entry->name), std_kind(sv_from_cstr(entry->kind)), sv_from_cstr(entry->signature),
        sv_from_cstr(entry->doc), sv_from_cstr(entry->module));
}

static void add_matches(CompletionBuilder *builder, HaskellMatches matches, const HaskellParsedImport *filter,
                        HaskellStdEntries *stdlib) {
    for (size_t i = 0; i < matches.declarations.len; i++) {
        HaskellDeclRef ref = matches.declarations.items[i];
        const HaskellFileDecls *file = builder->lookup.files[ref.file];
        const HaskellDecl *decl = &file->table.declarations.items[ref.index];
        if (!filter || haskell_import_brings(filter, str_view(&decl->name))) add_decl(builder, file, decl);
    }
    for (size_t i = 0; i < matches.stdlib.len; i++) {
        const HaskellStdEntry *entry = matches.stdlib.items[i];
        if (!filter || haskell_import_brings(filter, sv_from_cstr(entry->name))) array_push(stdlib, entry);
    }
    haskell_matches_free(&matches);
}

static bool is_import_prefix(StrView line) {
    StrView text = sv_trim(line);
    return sv_starts_with(text, SV_LIT("import")) && sv_find_char(text, '(', 0) == SV_NPOS &&
           (text.len == 6 || text.ptr[6] == ' ');
}

static int word_start(StrView line, int col, bool dots) {
    while (col > 0) {
        unsigned char c = (unsigned char)line.ptr[col - 1];
        if (!haskell_id_char(c) && !(dots && c == '.')) break;
        col--;
    }
    return col;
}

static bool import_completion(CompletionBuilder *builder, StrView line, bool qualified) {
    if (!is_import_prefix(sv_sub(line, 0, (size_t)builder->end))) return false;
    int start = word_start(line, builder->start, true);
    StrView prefix = sv_sub(line, (size_t)start, (size_t)(builder->end - start));
    StrMap modules;
    strmap_init(&modules, 1);
    for (size_t i = 0; i < builder->lookup.count; i++) {
        StrView module = builder->lookup.files[i]->module;
        if (module.len) strmap_put(&modules, module, NULL);
    }
    const HaskellNames *stdlib = &builder->lookup.stdlib->modules;
    for (size_t i = 0; i < stdlib->len; i++) strmap_put(&modules, stdlib->items[i], NULL);
    size_t *order = strmap_sorted_order(&modules);
    for (size_t i = 0; i < strmap_len(&modules); i++) {
        StrView name = strmap_key_at(&modules, order[i]);
        if (!match_prefix(name, prefix) || sv_eq(name, builder->lookup.files[0]->module)) continue;
        HaskellCompletion item = {
            .label = str_from(name), .kind = COMPLETION_MODULE, .start = start, .end = builder->end,
        };
        array_push(&builder->items, item);
    }
    free(order);
    strmap_free(&modules);
    if (!builder->items.len && qualified) return false;
    if (builder->prefix.len) {
        add(builder, SV_LIT("qualified"), COMPLETION_KEYWORD, (StrView){0}, (StrView){0}, (StrView){0});
        add(builder, SV_LIT("as"), COMPLETION_KEYWORD, (StrView){0}, (StrView){0}, (StrView){0});
        add(builder, SV_LIT("hiding"), COMPLETION_KEYWORD, (StrView){0}, (StrView){0}, (StrView){0});
    }
    return true;
}

static void qualified_completion(CompletionBuilder *builder, StrView qualifier) {
    const HaskellFileDecls *file = builder->lookup.files[0];
    HaskellNames modules = haskell_modules_for(file, qualifier);
    StrMap seen;
    strmap_init(&seen, 1);
    HaskellStdEntries stdlib = {0};
    for (size_t i = 0; i < modules.len; i++) {
        add_matches(builder, haskell_module_names(builder->lookup, modules.items[i], &seen), NULL, &stdlib);
    }
    if (sv_eq(file->module, qualifier)) {
        for (size_t i = 0; i < file->table.declarations.len; i++) add_decl(builder, file, &file->table.declarations.items[i]);
    }
    for (size_t i = 0; i < stdlib.len; i++) add_std(builder, stdlib.items[i]);
    array_free(&stdlib);
    strmap_free(&seen);
    haskell_names_free(&modules);

    Str path = str_from(qualifier);
    str_push(&path, '.');
    StrMap submodules;
    strmap_init(&submodules, 1);
    const HaskellNames *names = &builder->lookup.stdlib->modules;
    for (size_t i = 0; i < names->len; i++) {
        StrView module = names->items[i];
        if (module.len <= path.len || !sv_starts_with(module, str_view(&path))) continue;
        StrView rest = sv_tail(module, path.len);
        size_t dot = sv_find_char(rest, '.', 0);
        strmap_put(&submodules, sv_sub(rest, 0, dot), NULL);
    }
    size_t *order = strmap_sorted_order(&submodules);
    size_t prefix_len = path.len;
    for (size_t i = 0; i < strmap_len(&submodules); i++) {
        StrView name = strmap_key_at(&submodules, order[i]);
        str_truncate(&path, prefix_len);
        str_append(&path, name);
        add(builder, name, COMPLETION_MODULE, str_view(&path), (StrView){0}, (StrView){0});
    }
    free(order);
    strmap_free(&submodules);
    str_free(&path);
}

static void unqualified_completion(CompletionBuilder *builder, size_t token) {
    const HaskellFileDecls *file = builder->lookup.files[0];
    for (size_t i = 0; i < file->locals.len; i++) {
        const HaskellBinding *local = &file->locals.items[i];
        if (token < local->scope_start || token > local->scope_end) continue;
        Str detail = {0};
        StrView label = SV_LIT("local");
        if (local->type.len) {
            str_append(&detail, local->name);
            str_append_cstr(&detail, " :: ");
            str_append(&detail, str_view(&local->type));
            label = str_view(&detail);
        }
        add(builder, local->name, COMPLETION_VARIABLE, label, (StrView){0}, (StrView){0});
        str_free(&detail);
    }
    for (size_t i = 0; i < file->table.declarations.len; i++) add_decl(builder, file, &file->table.declarations.items[i]);

    StrMap seen;
    strmap_init(&seen, 1);
    HaskellStdEntries stdlib = {0};
    for (size_t i = 0; i < file->imports.len; i++) {
        const HaskellParsedImport *import = &file->imports.items[i];
        if (!import->qualified) add_matches(builder, haskell_module_names(builder->lookup, import->module, &seen), import, &stdlib);
    }
    for (size_t i = 0; i < stdlib.len; i++) add_std(builder, stdlib.items[i]);
    if (haskell_implicit_prelude(file)) {
        const HaskellStdEntries *prelude = haskell_std_module(builder->lookup.stdlib, SV_LIT("Prelude"));
        if (prelude) {
            for (size_t i = 0; i < prelude->len; i++) add_std(builder, prelude->items[i]);
        }
    }
    array_free(&stdlib);
    strmap_free(&seen);

    for (size_t i = 0; i < sizeof(keywords) / sizeof(keywords[0]); i++) {
        add(builder, sv_from_cstr(keywords[i]), COMPLETION_KEYWORD, (StrView){0}, (StrView){0}, (StrView){0});
    }
    for (size_t i = 0; i < file->imports.len; i++) {
        const HaskellParsedImport *import = &file->imports.items[i];
        Str detail = str_from_cstr(import->qualified ? "import qualified " : "import ");
        str_append(&detail, import->module);
        add(builder, import->alias.len ? import->alias : import->module, COMPLETION_MODULE, str_view(&detail), (StrView){0}, (StrView){0});
        str_free(&detail);
    }
}

HaskellCompletions haskell_complete(HaskellLookup lookup, const HaskellTokens *tokens, StrView line, int row, int col) {
    HaskellCompletions empty = {0};
    if (!lookup.count) return empty;
    if (col < 0) col = 0;
    if ((size_t)col > line.len) col = (int)line.len;
    int at = haskell_token_at(tokens, row, col > 0 ? col - 1 : 0);
    if (at >= 0) {
        const HaskellToken *token = &tokens->items[at];
        bool inside = (token->line < row || token->col < col) && (token->end_line > row || col < token->end_col ||
                      (token->kind == HS_TOK_COMMENT && sv_starts_with(token->text, SV_LIT("--"))));
        if (inside && (token->kind == HS_TOK_STRING || token->kind == HS_TOK_COMMENT || token->kind == HS_TOK_CHAR)) return empty;
    }
    int start = word_start(line, col, false);
    StrView qualifier = {0};
    bool record_dot = false;
    if (start > 0 && line.ptr[start - 1] == '.') {
        int chain_start = word_start(line, start - 1, true);
        StrView chain = sv_sub(line, (size_t)chain_start, (size_t)(start - 1 - chain_start));
        if (chain.len && isupper((unsigned char)chain.ptr[0])) qualifier = chain;
        else if (chain.len && haskell_id_start((unsigned char)chain.ptr[0])) record_dot = true;
    }
    CompletionBuilder builder = {
        .lookup = lookup, .prefix = sv_sub(line, (size_t)start, (size_t)(col - start)),
        .start = start, .end = col,
    };
    strmap_init(&builder.seen, 1);
    if (!import_completion(&builder, line, qualifier.len != 0)) {
        if (qualifier.len) {
            qualified_completion(&builder, qualifier);
        } else if (record_dot) {
            for (size_t i = 0; i < lookup.count; i++) {
                const HaskellFileDecls *file = lookup.files[i];
                for (size_t j = 0; j < file->table.declarations.len; j++) {
                    const HaskellDecl *decl = &file->table.declarations.items[j];
                    if (decl->kind == HS_DECL_FIELD) add_decl(&builder, file, decl);
                }
            }
        } else {
            size_t token = haskell_token_lower_bound(tokens, row, col);
            unqualified_completion(&builder, token ? token - 1 : 0);
        }
    }
    strmap_free(&builder.seen);
    return builder.items;
}

void haskell_completions_free(HaskellCompletions *completions) {
    for (size_t i = 0; i < completions->len; i++) {
        HaskellCompletion *item = &completions->items[i];
        str_free(&item->label);
        str_free(&item->detail);
        str_free(&item->documentation);
    }
    array_free(completions);
}
