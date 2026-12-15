#include "haskell_lsp_lookup.h"
#include <ctype.h>

HaskellStdIndex haskell_std_index(void) {
    HaskellStdIndex index = {0};
    strmap_init(&index.by_module, sizeof(HaskellStdEntries));
    strmap_init(&index.by_name, sizeof(HaskellStdEntries));
    for (size_t i = 0; i < kHaskellStdCount; i++) {
        const HaskellStdEntry *entry = &kHaskellStd[i];
        StrView module = sv_from_cstr(entry->module);
        bool added;
        HaskellStdEntries *members = strmap_put(&index.by_module, module, &added);
        if (added) array_push(&index.modules, module);
        array_push(members, entry);
        HaskellStdEntries *names = strmap_put(&index.by_name, sv_from_cstr(entry->name), NULL);
        array_push(names, entry);
    }
    return index;
}

static void free_std_map(StrMap *map) {
    for (size_t i = 0; i < strmap_len(map); i++) {
        HaskellStdEntries *entries = strmap_value_at(map, i);
        array_free(entries);
    }
    strmap_free(map);
}

void haskell_std_index_free(HaskellStdIndex *index) {
    free_std_map(&index->by_module);
    free_std_map(&index->by_name);
    array_free(&index->modules);
}

const HaskellStdEntries *haskell_std_module(const HaskellStdIndex *index, StrView module) {
    if (sv_eq_cstr(module, "Data.Map") || sv_eq_cstr(module, "Data.Map.Lazy")) module = SV_LIT("Data.Map.Strict");
    if (sv_eq_cstr(module, "Data.ByteString.Char8")) module = SV_LIT("Data.ByteString");
    if (sv_eq_cstr(module, "Data.List.NonEmpty") || sv_eq_cstr(module, "Control.Monad.IO.Class") ||
        sv_eq_cstr(module, "Control.Monad.ST")) return NULL;
    return strmap_get(&index->by_module, module);
}

const HaskellStdEntries *haskell_std_name(const HaskellStdIndex *index, StrView name) {
    return strmap_get(&index->by_name, name);
}

static bool has_name(const HaskellNames *names, StrView name) {
    for (size_t i = 0; i < names->len; i++) {
        if (sv_eq(names->items[i], name)) return true;
    }
    return false;
}

HaskellNames haskell_modules_for(const HaskellFileDecls *file, StrView qualifier) {
    HaskellNames modules = {0};
    for (size_t i = 0; i < file->imports.len; i++) {
        const HaskellParsedImport *import = &file->imports.items[i];
        if ((sv_eq(import->alias, qualifier) || sv_eq(import->module, qualifier)) && !has_name(&modules, import->module)) {
            array_push(&modules, import->module);
        }
    }
    if (!modules.len) array_push(&modules, qualifier);
    return modules;
}

void haskell_names_free(HaskellNames *names) { array_free(names); }

bool haskell_import_brings(const HaskellParsedImport *import, StrView name) {
    if (import->qualified) return false;
    if (!import->has_list) return true;
    bool listed = has_name(&import->names, name);
    return import->hiding ? !listed : listed || import->list_has_subs;
}

bool haskell_implicit_prelude(const HaskellFileDecls *file) {
    if (file->no_prelude) return false;
    for (size_t i = 0; i < file->imports.len; i++) {
        if (sv_eq_cstr(file->imports.items[i].module, "Prelude")) return false;
    }
    return true;
}

static void append_file_names(HaskellLookup lookup, size_t file, StrView name, HaskellMatches *out) {
    const HaskellDeclIndices *indices = haskell_file_find_decls(&lookup.files[file]->table, name);
    if (!indices) return;
    for (size_t i = 0; i < indices->len; i++) array_push(&out->declarations, ((HaskellDeclRef){file, indices->items[i]}));
}

static size_t match_count(const HaskellMatches *out) {
    return out->declarations.len + out->stdlib.len;
}

void haskell_lookup_module_append(HaskellLookup lookup, StrView module, StrView name, HaskellMatches *out, int depth) {
    if (depth > 4) return;
    size_t before = match_count(out);
    for (size_t i = 0; i < lookup.count; i++) {
        const HaskellFileDecls *file = lookup.files[i];
        if (!file->module.len || !sv_eq(file->module, module)) continue;
        append_file_names(lookup, i, name, out);
        if (match_count(out) > before) continue;
        for (size_t j = 0; j < file->reexports.len; j++) {
            const HaskellReexport *entry = &file->reexports.items[j];
            if (entry->name.len && !sv_eq(entry->name, name)) continue;
            HaskellNames modules = haskell_modules_for(file, entry->qualifier);
            for (size_t k = 0; k < modules.len; k++) haskell_lookup_module_append(lookup, modules.items[k], name, out, depth + 1);
            haskell_names_free(&modules);
        }
    }
    if (match_count(out) > before) return;
    const HaskellStdEntries *entries = haskell_std_module(lookup.stdlib, module);
    if (!entries) return;
    for (size_t i = 0; i < entries->len; i++) {
        if (sv_eq_cstr(name, entries->items[i]->name)) array_push(&out->stdlib, entries->items[i]);
    }
}

HaskellMatches haskell_lookup_module(HaskellLookup lookup, StrView module, StrView name) {
    HaskellMatches out = {0};
    haskell_lookup_module_append(lookup, module, name, &out, 0);
    return out;
}

HaskellMatches haskell_lookup_unqualified(HaskellLookup lookup, StrView name) {
    HaskellMatches out = {0};
    if (!lookup.count) return out;
    const HaskellFileDecls *file = lookup.files[0];
    append_file_names(lookup, 0, name, &out);
    if (match_count(&out)) return out;
    for (size_t i = 0; i < file->imports.len; i++) {
        const HaskellParsedImport *import = &file->imports.items[i];
        if (haskell_import_brings(import, name)) haskell_lookup_module_append(lookup, import->module, name, &out, 0);
    }
    if (!match_count(&out) && haskell_implicit_prelude(file)) haskell_lookup_module_append(lookup, SV_LIT("Prelude"), name, &out, 0);
    if (match_count(&out)) return out;
    for (size_t i = 0; i < lookup.count; i++) {
        append_file_names(lookup, i, name, &out);
        if (out.declarations.len > 20) break;
    }
    if (out.declarations.len) return out;
    const HaskellStdEntries *entries = haskell_std_name(lookup.stdlib, name);
    if (entries) {
        for (size_t i = 0; i < entries->len; i++) array_push(&out.stdlib, entries->items[i]);
    }
    return out;
}

HaskellMatches haskell_lookup_qualified(HaskellLookup lookup, StrView qualifier, StrView name) {
    HaskellMatches out = {0};
    if (!lookup.count) return out;
    const HaskellFileDecls *file = lookup.files[0];
    HaskellNames modules = haskell_modules_for(file, qualifier);
    for (size_t i = 0; i < modules.len; i++) haskell_lookup_module_append(lookup, modules.items[i], name, &out, 0);
    haskell_names_free(&modules);
    if (!out.declarations.len && sv_eq(qualifier, file->module)) append_file_names(lookup, 0, name, &out);
    return out;
}

static void collect_names(HaskellLookup lookup, StrView module, StrMap *seen, HaskellMatches *out) {
    bool added;
    strmap_put(seen, module, &added);
    if (!added || strmap_len(seen) > 12) return;
    for (size_t i = 0; i < lookup.count; i++) {
        const HaskellFileDecls *file = lookup.files[i];
        if (!file->module.len || !sv_eq(file->module, module)) continue;
        for (size_t j = 0; j < file->table.declarations.len; j++) {
            HaskellDeclKind kind = file->table.declarations.items[j].kind;
            if (kind == HS_DECL_MODULE || kind == HS_DECL_INSTANCE) continue;
            array_push(&out->declarations, ((HaskellDeclRef){i, (int)j}));
        }
        for (size_t j = 0; j < file->reexports.len; j++) {
            const HaskellReexport *entry = &file->reexports.items[j];
            HaskellNames modules = haskell_modules_for(file, entry->qualifier);
            for (size_t k = 0; k < modules.len; k++) {
                if (!entry->name.len) {
                    collect_names(lookup, modules.items[k], seen, out);
                } else {
                    haskell_lookup_module_append(lookup, modules.items[k], entry->name, out, 1);
                }
            }
            haskell_names_free(&modules);
        }
    }
    const HaskellStdEntries *entries = haskell_std_module(lookup.stdlib, module);
    if (entries) {
        for (size_t i = 0; i < entries->len; i++) array_push(&out->stdlib, entries->items[i]);
    }
}

HaskellMatches haskell_module_names(HaskellLookup lookup, StrView module, StrMap *seen) {
    HaskellMatches out = {0};
    collect_names(lookup, module, seen, &out);
    return out;
}

void haskell_matches_free(HaskellMatches *matches) {
    array_free(&matches->declarations);
    array_free(&matches->stdlib);
}

static bool token_is_name(const HaskellToken *token) {
    return token->kind == HS_TOK_VAR_ID || token->kind == HS_TOK_CON_ID ||
           token->kind == HS_TOK_VAR_SYM || token->kind == HS_TOK_CON_SYM;
}

static const HaskellBinding *local_at(const HaskellFileDecls *file, size_t index, StrView name) {
    const HaskellBinding *best = NULL;
    for (size_t i = 0; i < file->locals.len; i++) {
        const HaskellBinding *local = &file->locals.items[i];
        if (index < local->scope_start || index > local->scope_end || !sv_eq(local->name, name)) continue;
        if (!best || local->token <= index) best = local;
    }
    return best;
}

static bool declaration_at(const HaskellDecl *decl, const HaskellToken *token) {
    return (decl->line == token->line && decl->col == token->col) ||
           (decl->def_line == token->line && decl->def_col == token->col);
}

HaskellTarget haskell_resolve_token(HaskellLookup lookup, const HaskellTokens *tokens, size_t index) {
    HaskellTarget target = {0};
    if (!lookup.count || index >= tokens->len) return target;
    const HaskellToken *token = &tokens->items[index];
    if (!token_is_name(token)) return target;
    const HaskellFileDecls *file = lookup.files[0];
    for (size_t i = 0; i < file->imports.len; i++) {
        const HaskellParsedImport *import = &file->imports.items[i];
        if (import->line == token->line && import->col == token->col) {
            target.module = import->module;
            return target;
        }
    }
    if (file->module_line == token->line && file->module_col == token->col) {
        target.module = file->module;
        return target;
    }
    if (token->qual.len) {
        target.matches = haskell_lookup_qualified(lookup, token->qual, token->name);
        return target;
    }
    for (size_t i = 0; i < file->table.declarations.len; i++) {
        const HaskellDecl *decl = &file->table.declarations.items[i];
        if (decl->kind == HS_DECL_MODULE || decl->kind == HS_DECL_INSTANCE || !declaration_at(decl, token)) continue;
        array_push(&target.matches.declarations, ((HaskellDeclRef){0, (int)i}));
        return target;
    }
    target.local = local_at(file, index, token->name);
    if (!target.local) target.matches = haskell_lookup_unqualified(lookup, token->name);
    return target;
}

static HaskellNameRange name_range(const HaskellToken *token) {
    int col = token->col;
    if (token->qual.len) col += (int)token->qual.len + 1;
    return (HaskellNameRange){token->line, col, col + (int)token->name.len};
}

HaskellDefinitions haskell_definitions(HaskellLookup lookup, const HaskellTokens *tokens, size_t index, int line, int col) {
    HaskellDefinitions out = {0};
    if (!lookup.count || index >= tokens->len) return out;
    const HaskellToken *token = &tokens->items[index];
    HaskellTarget target = {0};
    HaskellNames modules = {0};
    if (token->qual.len && token->line == line && col < token->col + (int)token->qual.len) {
        modules = haskell_modules_for(lookup.files[0], token->qual);
        target.module = modules.items[0];
    } else {
        target = haskell_resolve_token(lookup, tokens, index);
    }
    if (target.module.len) {
        for (size_t i = 1; i < lookup.count; i++) {
            const HaskellFileDecls *file = lookup.files[i];
            if (!sv_eq(file->module, target.module)) continue;
            int module_line = file->module_line < 0 ? 0 : file->module_line;
            array_push(&out, ((HaskellDefinition){file->path, {module_line, file->module_col, file->module_col + (int)file->module.len}}));
        }
    } else if (target.local) {
        const HaskellToken *binding = &tokens->items[target.local->token];
        array_push(&out, ((HaskellDefinition){{0}, {binding->line, binding->col, binding->end_col}}));
    } else {
        for (size_t i = 0; i < target.matches.declarations.len && i < 12; i++) {
            HaskellDeclRef ref = target.matches.declarations.items[i];
            const HaskellDecl *decl = &lookup.files[ref.file]->table.declarations.items[ref.index];
            HaskellNameRange range = {decl->line, decl->col, decl->end_col};
            if (!ref.file && decl->line == token->line && decl->col == token->col && decl->def_line >= 0) {
                range = (HaskellNameRange){decl->def_line, decl->def_col, decl->def_col + (int)decl->name.len};
            }
            array_push(&out, ((HaskellDefinition){ref.file ? lookup.files[ref.file]->path : (StrView){0}, range}));
        }
    }
    haskell_names_free(&modules);
    haskell_matches_free(&target.matches);
    return out;
}

void haskell_definitions_free(HaskellDefinitions *definitions) { array_free(definitions); }

static bool reference_matches(const HaskellFileDecls *file, const HaskellBinding *target,
                              const HaskellToken *token, size_t index, const StrMap *modules) {
    if (target) {
        return !token->qual.len && index >= target->scope_start && index <= target->scope_end &&
               local_at(file, index, token->name) == target;
    }
    if (!token->qual.len) return local_at(file, index, token->name) == NULL;
    HaskellNames candidates = haskell_modules_for(file, token->qual);
    bool match = false;
    for (size_t i = 0; i < candidates.len && !match; i++) match = strmap_has(modules, candidates.items[i]);
    haskell_names_free(&candidates);
    return match;
}

static uint64_t position_key(int line, int col) {
    return ((uint64_t)(uint32_t)line << 32) | (uint32_t)col;
}

HaskellReferences haskell_references(HaskellLookup lookup, HaskellExtractInput input, size_t index) {
    HaskellReferences out = {0};
    if (!lookup.count || index >= input.tokens->len) return out;
    HaskellTarget target = haskell_resolve_token(lookup, input.tokens, index);
    if (target.module.len) {
        haskell_matches_free(&target.matches);
        return out;
    }
    const HaskellFileDecls *file = lookup.files[0];
    StrView name = input.tokens->items[index].name;
    StrMap modules;
    IntMap definitions;
    strmap_init(&modules, 1);
    intmap_init(&definitions, 1);
    if (!target.local) {
        for (size_t i = 0; i < file->table.declarations.len; i++) {
            const HaskellDecl *decl = &file->table.declarations.items[i];
            if (!sv_eq(str_view(&decl->name), name)) continue;
            intmap_put(&definitions, position_key(decl->line, decl->col), NULL);
            if (decl->def_line >= 0) intmap_put(&definitions, position_key(decl->def_line, decl->def_col), NULL);
        }
        for (size_t i = 0; i < target.matches.declarations.len; i++) {
            size_t origin = target.matches.declarations.items[i].file;
            strmap_put(&modules, lookup.files[origin]->module, NULL);
        }
        for (size_t i = 0; i < target.matches.stdlib.len; i++) {
            strmap_put(&modules, sv_from_cstr(target.matches.stdlib.items[i]->module), NULL);
        }
    }
    for (size_t i = 0; i < input.code->len; i++) {
        size_t token_index = input.code->items[i];
        const HaskellToken *token = &input.tokens->items[token_index];
        if (!token_is_name(token) || !sv_eq(token->name, name) ||
            !reference_matches(file, target.local, token, token_index, &modules)) continue;
        bool definition = target.local ? target.local->token == token_index
                                       : intmap_has(&definitions, position_key(token->line, token->col));
        array_push(&out, ((HaskellReference){name_range(token), definition}));
    }
    intmap_free(&definitions);
    strmap_free(&modules);
    haskell_matches_free(&target.matches);
    return out;
}

void haskell_references_free(HaskellReferences *references) { array_free(references); }

HaskellRenameSite haskell_rename_site(HaskellLookup lookup, const HaskellTokens *tokens, size_t index) {
    HaskellRenameSite out = {0};
    if (!lookup.count || index >= tokens->len) return out;
    const HaskellToken *token = &tokens->items[index];
    if (token->kind != HS_TOK_VAR_ID && token->kind != HS_TOK_CON_ID) return out;
    HaskellTarget target = haskell_resolve_token(lookup, tokens, index);
    bool own = target.local != NULL;
    for (size_t i = 0; i < target.matches.declarations.len && !own; i++) own = target.matches.declarations.items[i].file == 0;
    if (own) out = (HaskellRenameSite){token->name, name_range(token)};
    haskell_matches_free(&target.matches);
    return out;
}

bool haskell_rename_valid(StrView current, StrView replacement) {
    if (!current.len || !replacement.len || !haskell_id_start((unsigned char)replacement.ptr[0]) ||
        haskell_keyword(replacement)) return false;
    if ((isupper((unsigned char)current.ptr[0]) != 0) != (isupper((unsigned char)replacement.ptr[0]) != 0)) return false;
    for (size_t i = 1; i < replacement.len; i++) {
        if (!haskell_id_char((unsigned char)replacement.ptr[i])) return false;
    }
    return true;
}
