#include "haskell_lsp_docs.h"

#include <ctype.h>
#include <string.h>

#include "haskell_haddock.h"

static void append_owned(Str *out, Str formatted) {
    str_append(out, str_view(&formatted));
    str_free(&formatted);
}

static Str signature_block(StrView signature) {
    Str out = str_from_cstr("```haskell\n");
    str_append(&out, signature);
    str_append_cstr(&out, "\n```");
    return out;
}

static void append_owner(Str *out, const char *relationship, StrView owner) {
    str_append_cstr(out, relationship);
    append_owned(out, haskell_haddock_code(owner));
    str_push(out, '.');
}

static void append_doc(Str *out, StrView doc) {
    if (!doc.len) return;
    str_append_cstr(out, "\n\n");
    append_owned(out, haskell_haddock_markdown(doc));
}

static void append_module(Str *out, StrView module) {
    if (!module.len) return;
    str_append_cstr(out, "\n\n*");
    str_append(out, module);
    str_push(out, '*');
}

Str haskell_parameter_markdown(StrView doc) {
    Str collapsed = {0};
    bool space = false;
    for (size_t i = 0; i < doc.len; i++) {
        unsigned char c = (unsigned char)doc.ptr[i];
        if (isspace(c)) {
            space = collapsed.len != 0;
        } else {
            if (space) str_push(&collapsed, ' ');
            space = false;
            str_push(&collapsed, (char)c);
        }
    }
    Str out = haskell_haddock_inline(str_view(&collapsed));
    str_free(&collapsed);
    return out;
}

Str haskell_decl_markdown(const HaskellDecl *decl, StrView module) {
    Str out = signature_block(str_view(&decl->signature));
    StrView owner = str_view(&decl->container);
    switch (decl->kind) {
    case HS_DECL_CONSTRUCTOR: append_owner(&out, "\n\nConstructor of ", owner); break;
    case HS_DECL_FIELD: append_owner(&out, "\n\nField of ", owner); break;
    case HS_DECL_METHOD: append_owner(&out, "\n\nMethod of class ", owner); break;
    default: break;
    }
    append_doc(&out, str_view(&decl->doc));
    bool has_args = false;
    for (size_t i = 0; i + 1 < decl->parts.len; i++) {
        const HaskellTypePart *arg = &decl->parts.items[i];
        if (!arg->doc.len) continue;
        str_append_cstr(&out, has_args ? "\n- " : "\n\n**Arguments**\n\n- ");
        has_args = true;
        append_owned(&out, haskell_haddock_code(str_view(&arg->text)));
        str_append_cstr(&out, " — ");
        append_owned(&out, haskell_parameter_markdown(str_view(&arg->doc)));
    }
    if (decl->parts.len) {
        const HaskellTypePart *result = &decl->parts.items[decl->parts.len - 1];
        if (result->doc.len) {
            str_append_cstr(&out, "\n\n**Returns** ");
            append_owned(&out, haskell_haddock_code(str_view(&result->text)));
            str_append_cstr(&out, " — ");
            append_owned(&out, haskell_parameter_markdown(str_view(&result->doc)));
        }
    }
    append_module(&out, module);
    return out;
}

Str haskell_members_markdown(const HaskellDeclTable *table, const HaskellDecl *owner) {
    Str out = {0};
    size_t count = 0;
    for (size_t i = 0; i < table->declarations.len && count < 200; i++) {
        const HaskellDecl *decl = &table->declarations.items[i];
        if (decl->kind != HS_DECL_CONSTRUCTOR && decl->kind != HS_DECL_FIELD &&
            decl->kind != HS_DECL_METHOD && decl->kind != HS_DECL_FAMILY) continue;
        if (!sv_eq(str_view(&decl->container), str_view(&owner->name))) continue;
        if (!count) str_append_cstr(&out, owner->kind == HS_DECL_CLASS ? "**Methods**\n\n" : "**Constructors and fields**\n\n");
        else str_push(&out, '\n');
        count++;
        const Str *label = decl->kind == HS_DECL_CONSTRUCTOR && decl->signature.len > 80 ? &decl->name : &decl->signature;
        str_append_cstr(&out, "- ");
        append_owned(&out, haskell_haddock_code(str_view(label)));
        Str summary = haskell_haddock_first_sentence(str_view(&decl->doc));
        if (summary.len) {
            str_append_cstr(&out, " — ");
            str_append(&out, str_view(&summary));
        }
        str_free(&summary);
    }
    return out;
}

Str haskell_std_markdown(const HaskellStdEntry *entry) {
    Str out = signature_block(sv_from_cstr(entry->signature));
    if (strcmp(entry->kind, "method") == 0) append_owner(&out, "\n\nMethod of class ", sv_from_cstr(entry->container));
    if (strcmp(entry->kind, "constructor") == 0) append_owner(&out, "\n\nConstructor of ", sv_from_cstr(entry->container));
    append_doc(&out, sv_from_cstr(entry->doc));
    append_module(&out, sv_from_cstr(entry->module));
    return out;
}

static bool module_exists(HaskellLookup lookup, StrView module) {
    for (size_t i = 0; i < lookup.count; i++) {
        if (sv_eq(lookup.files[i]->module, module)) return true;
    }
    return false;
}

static Str module_markdown(HaskellLookup lookup, StrView module) {
    Str header = str_from_cstr("module ");
    str_append(&header, module);
    Str out = signature_block(str_view(&header));
    str_free(&header);
    for (size_t i = 0; i < lookup.count; i++) {
        const HaskellFileDecls *file = lookup.files[i];
        if (sv_eq(file->module, module) && file->module_doc.len) {
            append_doc(&out, str_view(&file->module_doc));
            break;
        }
    }
    const HaskellStdEntries *entries = haskell_std_module(lookup.stdlib, module);
    if (entries && entries->len) str_appendf(&out, "\n\n(%zu names known to mep-haskell-lsp)", entries->len);
    return out;
}

static bool type_decl(HaskellDeclKind kind) {
    return kind == HS_DECL_DATA || kind == HS_DECL_NEWTYPE || kind == HS_DECL_TYPE ||
           kind == HS_DECL_FAMILY || kind == HS_DECL_CLASS;
}

static void separator(Str *out) {
    if (out->len) str_append_cstr(out, "\n\n---\n\n");
}

static Str matches_markdown(HaskellLookup lookup, const HaskellMatches *matches, bool full) {
    Str out = {0};
    int shown = 0;
    int limit = full ? 12 : 4;
    int passes = full ? 2 : 1;
    for (int pass = 0; pass < passes; pass++) {
        for (size_t i = 0; i < matches->declarations.len && shown < limit; i++) {
            HaskellDeclRef ref = matches->declarations.items[i];
            const HaskellFileDecls *file = lookup.files[ref.file];
            const HaskellDecl *decl = &file->table.declarations.items[ref.index];
            bool is_type = type_decl(decl->kind);
            if (full && is_type != (pass == 0)) continue;
            separator(&out);
            append_owned(&out, haskell_decl_markdown(decl, file->module));
            if (full && is_type) {
                Str members = haskell_members_markdown(&file->table, decl);
                if (members.len) str_append_cstr(&out, "\n\n");
                append_owned(&out, members);
            }
            shown++;
        }
    }
    for (size_t i = 0; i < matches->stdlib.len && shown < limit; i++, shown++) {
        separator(&out);
        append_owned(&out, haskell_std_markdown(matches->stdlib.items[i]));
    }
    return out;
}

Str haskell_hover_markdown(HaskellLookup lookup, const HaskellTokens *tokens, size_t index, int line, int col,
                           HaskellNameRange *range, int *end_line) {
    const HaskellToken *token = &tokens->items[index];
    *range = (HaskellNameRange){token->line, token->col, token->end_col};
    *end_line = token->end_line;
    if (token->qual.len && token->line == line && col < token->col + (int)token->qual.len) {
        HaskellNames modules = haskell_modules_for(lookup.files[0], token->qual);
        Str out = module_markdown(lookup, modules.items[0]);
        haskell_names_free(&modules);
        range->end_col = token->col + (int)token->qual.len;
        *end_line = token->line;
        return out;
    }
    HaskellTarget target = haskell_resolve_token(lookup, tokens, index);
    Str out;
    if (target.module.len) {
        out = module_markdown(lookup, target.module);
    } else if (target.local) {
        const HaskellBinding *binding = target.local;
        Str signature = str_from(binding->name);
        if (binding->type.len) {
            str_append_cstr(&signature, " :: ");
            str_append(&signature, str_view(&binding->type));
        }
        out = signature_block(str_view(&signature));
        str_free(&signature);
        str_appendf(&out, "\n\nLocal binding (line %d).", tokens->items[binding->token].line + 1);
    } else {
        out = matches_markdown(lookup, &target.matches, false);
    }
    haskell_matches_free(&target.matches);
    return out;
}

static bool has_matches(const HaskellMatches *matches) {
    return matches->declarations.len || matches->stdlib.len;
}

Str haskell_doc_for(HaskellLookup lookup, bool current_document, StrView name_in) {
    StrView name = sv_trim(name_in);
    if (name.len > 2 && name.ptr[0] == '(' && name.ptr[name.len - 1] == ')') name = sv_sub(name, 1, name.len - 2);
    if (!name.len) return (Str){0};
    if (module_exists(lookup, name) || (isupper((unsigned char)name.ptr[0]) &&
        haskell_std_module(lookup.stdlib, name) && sv_find_char(name, '.', 0) != SV_NPOS)) {
        return module_markdown(lookup, name);
    }

    HaskellMatches matches = {0};
    HaskellTokens tokens = haskell_lex(name);
    if (tokens.len == 1 && tokens.items[0].qual.len) {
        const HaskellToken *token = &tokens.items[0];
        if (current_document && lookup.count) {
            HaskellNames modules = haskell_modules_for(lookup.files[0], token->qual);
            for (size_t i = 0; i < modules.len; i++) {
                haskell_lookup_module_append(lookup, modules.items[i], token->name, &matches, 0);
            }
            haskell_names_free(&modules);
        } else {
            matches = haskell_lookup_module(lookup, token->qual, token->name);
        }
        if (!has_matches(&matches)) {
            if (module_exists(lookup, token->qual) || haskell_std_module(lookup.stdlib, token->qual)) {
                haskell_tokens_free(&tokens);
                haskell_matches_free(&matches);
                return (Str){0};
            }
            name = token->name;
        }
    }
    if (!has_matches(&matches)) {
        for (size_t i = 0; i < lookup.count; i++) {
            const HaskellDeclIndices *indices = haskell_file_find_decls(&lookup.files[i]->table, name);
            if (!indices) continue;
            for (size_t j = 0; j < indices->len; j++) {
                array_push(&matches.declarations, ((HaskellDeclRef){i, indices->items[j]}));
            }
        }
        const HaskellStdEntries *entries = matches.declarations.len ? NULL : haskell_std_name(lookup.stdlib, name);
        if (entries) {
            for (int pass = 0; pass < 2; pass++) {
                for (size_t i = 0; i < entries->len; i++) {
                    const HaskellStdEntry *entry = entries->items[i];
                    if ((strcmp(entry->module, "Prelude") == 0) == (pass == 0)) array_push(&matches.stdlib, entry);
                }
            }
        }
    }
    Str out = matches_markdown(lookup, &matches, true);
    haskell_matches_free(&matches);
    haskell_tokens_free(&tokens);
    return out;
}
