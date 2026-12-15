#include "rust_lsp_index_scan.h"
#include "rust_lex_text.h"
#include "base/mem.h"
#include <string.h>

const char* rust_index_kind_name(unsigned kind) {
    static const char* const names[] = {
        [RUST_INDEX_Module] = "mod", [RUST_INDEX_Struct] = "struct", [RUST_INDEX_Enum] = "enum",
        [RUST_INDEX_Union] = "union", [RUST_INDEX_Trait] = "trait", [RUST_INDEX_Impl] = "impl",
        [RUST_INDEX_Fn] = "fn", [RUST_INDEX_Method] = "method", [RUST_INDEX_AssocFn] = "fn",
        [RUST_INDEX_Const] = "const", [RUST_INDEX_Static] = "static", [RUST_INDEX_TypeAlias] = "type",
        [RUST_INDEX_AssocType] = "type", [RUST_INDEX_AssocConst] = "const", [RUST_INDEX_Macro] = "macro",
        [RUST_INDEX_Field] = "field", [RUST_INDEX_Variant] = "variant",
    };
    return kind < sizeof(names) / sizeof(*names) ? names[kind] : "item";
}

size_t rust_index_collapse(const char* src, size_t size, char* output) {
    size_t used = 0;
    bool space = false;
    for (size_t i = 0; i < size; ++i) {
        char c = src[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            space = true;
            continue;
        }
        if (space && used != 0 && output[used - 1] != '(' && output[used - 1] != '[' &&
            c != ')' && c != ']' && c != ',') output[used++] = ' ';
        space = false;
        output[used++] = c;
    }
    size_t kept = 0;
    for (size_t i = 0; i < used; ++i) {
        if (output[i] == ',' && i + 1 < used && (output[i + 1] == ')' || output[i + 1] == ']')) continue;
        output[kept++] = output[i];
    }
    return kept;
}

static bool is_open(RustLexTokenKind kind) {
    return kind == RUST_TOK_OpenParen || kind == RUST_TOK_OpenBrace || kind == RUST_TOK_OpenBracket;
}

static size_t partner(const RustLexStreamToken* tokens, size_t index) {
    return tokens[index].partner == UINT32_MAX ? index : tokens[index].partner;
}

size_t rust_index_skip_angles(const RustLexStreamToken* tokens, size_t start, size_t end) {
    int depth = 0;
    size_t i = start;
    for (; i < end; ++i) {
        RustLexTokenKind kind = tokens[i].token.kind;
        if (is_open(kind)) {
            i = partner(tokens, i);
            continue;
        }
        if (kind == RUST_TOK_Lt) ++depth;
        else if (kind == RUST_TOK_Shl) depth += 2;
        else if (kind == RUST_TOK_Gt || kind == RUST_TOK_Ge) --depth;
        else if (kind == RUST_TOK_Shr || kind == RUST_TOK_ShrEq) depth -= 2;
        else if (kind == RUST_TOK_Semi) return i;
        if (depth <= 0) return i + 1;
    }
    return i;
}

size_t rust_index_to_semi(const RustLexStreamToken* tokens, size_t start, size_t end) {
    for (size_t i = start; i < end; ++i) {
        RustLexTokenKind kind = tokens[i].token.kind;
        if (is_open(kind)) i = partner(tokens, i);
        else if (kind == RUST_TOK_Semi) return i;
    }
    return end;
}

size_t rust_index_to_body(const RustLexStreamToken* tokens, size_t start, size_t end, bool paren) {
    for (size_t i = start; i < end; ++i) {
        RustLexTokenKind kind = tokens[i].token.kind;
        if (kind == RUST_TOK_OpenBrace || kind == RUST_TOK_Semi || (paren && kind == RUST_TOK_OpenParen)) return i;
        if (kind == RUST_TOK_OpenParen || kind == RUST_TOK_OpenBracket) i = partner(tokens, i);
    }
    return end;
}

void rust_index_split_commas(const RustLexStreamToken* tokens, size_t start, size_t end,
                            RustIndexRangeSink sink, void* context) {
    int angle = 0;
    for (size_t i = start; i < end; ++i) {
        RustLexTokenKind kind = tokens[i].token.kind;
        if (is_open(kind)) {
            i = partner(tokens, i);
            continue;
        }
        if (kind == RUST_TOK_Lt) ++angle;
        else if (kind == RUST_TOK_Shl) angle += 2;
        else if (kind == RUST_TOK_Gt && angle > 0) --angle;
        else if (kind == RUST_TOK_Shr && angle > 0) angle = angle > 1 ? angle - 2 : 0;
        else if (kind == RUST_TOK_Comma && angle == 0) {
            if (i > start) sink(context, start, i);
            start = i + 1;
        }
    }
    if (end > start) sink(context, start, end);
}

static void trim_doc(Str* doc, size_t start) {
    while (doc->len > start && (doc->ptr[doc->len - 1] == '\n' || doc->ptr[doc->len - 1] == ' '))
        --doc->len;
    size_t lead = start;
    while (lead < doc->len && doc->ptr[lead] == '\n') ++lead;
    if (lead != start) {
        memmove(doc->ptr + start, doc->ptr + lead, doc->len - lead);
        doc->len -= lead - start;
    }
    if (doc->ptr) doc->ptr[doc->len] = '\0';
}

Str rust_index_documentation(const StrView* lines, size_t count) {
    Str doc = STR_INIT;
    for (size_t i = 0; i < count; ++i) {
        StrView line = lines[i];
        if (line.len && line.ptr[0] == ' ') line = sv_make(line.ptr + 1, line.len - 1);
        if (i) str_push(&doc, '\n');
        size_t newline = sv_find_char(line, '\n', 0);
        if (newline == SV_NPOS) {
            str_append(&doc, line);
            continue;
        }
        size_t block = doc.len;
        size_t start = 0;
        for (;;) {
            size_t end = newline == SV_NPOS ? line.len : newline;
            size_t star = start;
            while (star < end && (line.ptr[star] == ' ' || line.ptr[star] == '\t')) ++star;
            if (star < end && line.ptr[star] == '*') {
                start = star + 1;
                if (start < end && line.ptr[start] == ' ') ++start;
            }
            str_append_n(&doc, line.ptr + start, end - start);
            str_push(&doc, '\n');
            if (newline == SV_NPOS) break;
            start = newline + 1;
            newline = sv_find_char(line, '\n', start);
        }
        trim_doc(&doc, block);
    }
    trim_doc(&doc, 0);
    return doc;
}

static const RustLexCookedToken* token_at(RustIndexTokens source, size_t index) {
    return &source.tokens[index < source.count ? index : source.count].token;
}

static bool token_is(RustIndexTokens source, size_t index, RustLexTokenKind kind) {
    return index < source.count && token_at(source, index)->kind == kind;
}

static bool token_keyword(RustIndexTokens source, size_t index, RustLexKeyword keyword) {
    const RustLexCookedToken* token = token_at(source, index);
    return index < source.count && token->kind == RUST_TOK_Ident && !token->raw && token->keyword == keyword;
}

static StrView token_symbol(RustIndexTokens source, const RustLexCookedToken* token) {
    if (token->underscore_symbol) return SV_LIT("_");
    return sv_sub(source.text, token->symbol_start, token->symbol_end - token->symbol_start);
}

StrView rust_index_type_head(RustIndexTokens source, size_t start, size_t end) {
    StrView last = {0};
    for (size_t i = start; i < end; ++i) {
        const RustLexCookedToken* token = token_at(source, i);
        if (token->kind == RUST_TOK_Lt) break;
        if (token->kind == RUST_TOK_OpenParen || token->kind == RUST_TOK_OpenBracket) {
            if (last.len) break;
            end = partner(source.tokens, i);
        } else if (token->kind == RUST_TOK_Ident) {
            switch (token->keyword) {
            case RUST_KW_Mut: case RUST_KW_Dyn: case RUST_KW_Impl: case RUST_KW_For: break;
            default: last = token_symbol(source, token); break;
            }
        }
    }
    return last;
}

typedef struct { RustIndexTokens source; StrList names; } GenericNames;

static void add_generic_name(void* opaque, size_t start, size_t end) {
    (void)end;
    GenericNames* result = opaque;
    RustIndexTokens source = result->source;
    if (token_keyword(source, start, RUST_KW_Const)) ++start;
    if (token_is(source, start, RUST_TOK_Ident))
        strlist_push(&result->names, token_symbol(source, token_at(source, start)));
}

StrList rust_index_generic_names(RustIndexTokens source, size_t start, size_t end) {
    GenericNames result = {.source = source};
    if (token_is(source, start, RUST_TOK_Lt) && end > start + 1)
        rust_index_split_commas(source.tokens, start + 1, end - 1, add_generic_name, &result);
    return result.names;
}

void rust_index_imports_init(RustIndexImports* imports) {
    *imports = (RustIndexImports){0};
    strmap_init(&imports->aliases, sizeof(Str));
}

void rust_index_imports_free(RustIndexImports* imports) {
    for (size_t i = 0; i < strmap_len(&imports->aliases); ++i)
        str_free(strmap_value_at(&imports->aliases, i));
    strmap_free(&imports->aliases);
    strlist_free(&imports->globs);
}

static void parse_import(RustIndexImports* imports, RustIndexTokens source, size_t start, size_t end, StrView prefix);

typedef struct { RustIndexImports* imports; RustIndexTokens source; StrView prefix; } ImportGroup;

static void import_group_entry(void* opaque, size_t start, size_t end) {
    ImportGroup* group = opaque;
    parse_import(group->imports, group->source, start, end, group->prefix);
}

static void add_alias(RustIndexImports* imports, StrView alias, StrView path) {
    if (sv_eq_cstr(alias, "_")) return;
    Str* value = strmap_put(&imports->aliases, alias, NULL);
    str_clear(value);
    str_append(value, path);
}

static void parse_import(RustIndexImports* imports, RustIndexTokens source, size_t start, size_t end, StrView prefix) {
    Str path = str_from(prefix);
    if (token_is(source, start, RUST_TOK_PathSep)) ++start;
    for (size_t i = start; i < end;) {
        const RustLexCookedToken* token = token_at(source, i);
        if (token->kind == RUST_TOK_Ident && token->keyword != RUST_KW_As) {
            StrView segment = token_symbol(source, token);
            bool more = token_is(source, i + 1, RUST_TOK_PathSep);
            StrView alias = segment;
            bool self = sv_eq_cstr(segment, "self");
            if (!more && self) {
                size_t colon = sv_rfind_char(str_view(&path), ':');
                alias = colon == SV_NPOS ? str_view(&path) : sv_tail(str_view(&path), colon + 1);
            }
            if (!more && token_keyword(source, i + 1, RUST_KW_As) && token_is(source, i + 2, RUST_TOK_Ident))
                alias = token_symbol(source, token_at(source, i + 2));
            if (more || !self) {
                if (path.len) str_append_cstr(&path, "::");
                str_append(&path, segment);
            }
            if (more) {
                i += 2;
                continue;
            }
            if (!self || alias.len) add_alias(imports, alias, str_view(&path));
            break;
        }
        if (token->kind == RUST_TOK_Star) {
            strlist_push(&imports->globs, str_view(&path));
            break;
        }
        if (token->kind == RUST_TOK_OpenBrace) {
            ImportGroup group = {imports, source, str_view(&path)};
            rust_index_split_commas(source.tokens, i + 1, partner(source.tokens, i), import_group_entry, &group);
            break;
        }
        ++i;
    }
    str_free(&path);
}

void rust_index_imports_add(RustIndexImports* imports, RustIndexTokens source, size_t start, size_t end) {
    parse_import(imports, source, start, end, SV_LIT(""));
}

static Str collapsed_tokens(RustIndexTokens source, size_t start, size_t end) {
    Str out = STR_INIT;
    if (start >= end || start >= source.count) return out;
    uint32_t lo = token_at(source, start)->lo;
    uint32_t hi = token_at(source, end - 1)->hi;
    StrView text = sv_sub(source.text, lo, (size_t)hi - lo);
    out = str_from(text);
    if (out.len) str_truncate(&out, rust_index_collapse(text.ptr, text.len, out.ptr));
    return out;
}

typedef struct { RustIndexTokens source; RustIndexParameters params; } ParameterContext;

static void parameter(void* opaque, size_t start, size_t end) {
    ParameterContext* ctx = opaque;
    RustIndexTokens source = ctx->source;
    while (start < end && token_is(source, start, RUST_TOK_Pound) &&
           token_is(source, start + 1, RUST_TOK_OpenBracket))
        start = partner(source.tokens, start + 1) + 1;
    size_t receiver = start;
    while (receiver < end && (token_is(source, receiver, RUST_TOK_And) ||
                              token_is(source, receiver, RUST_TOK_AndAnd) ||
                              token_is(source, receiver, RUST_TOK_Lifetime) ||
                              token_keyword(source, receiver, RUST_KW_Mut))) ++receiver;
    if (token_keyword(source, receiver, RUST_KW_SelfLower)) {
        ctx->params.has_self = true;
        return;
    }
    size_t colon = end;
    for (size_t i = start; i < end; ++i) {
        RustLexTokenKind kind = token_at(source, i)->kind;
        if (is_open(kind)) i = partner(source.tokens, i);
        else if (kind == RUST_TOK_Colon) {
            colon = i;
            break;
        }
    }
    RustIndexParameter entry = {.text = collapsed_tokens(source, start, end)};
    if (colon < end) {
        entry.name = collapsed_tokens(source, start, colon);
        entry.type = collapsed_tokens(source, colon + 1, end);
    } else {
        entry.type = str_from(str_view(&entry.text));
    }
    array_push(&ctx->params.entries, entry);
}

RustIndexParameters rust_index_parameters(RustIndexTokens source, size_t start, size_t end) {
    ParameterContext context = {.source = source};
    rust_index_split_commas(source.tokens, start, end, parameter, &context);
    return context.params;
}

void rust_index_parameters_free(RustIndexParameters* parameters) {
    for (size_t i = 0; i < parameters->entries.len; ++i) {
        RustIndexParameter* entry = &parameters->entries.items[i];
        str_free(&entry->name);
        str_free(&entry->type);
        str_free(&entry->text);
    }
    array_free(&parameters->entries);
}

size_t rust_index_skip_visibility(RustIndexTokens source, size_t start, size_t end, bool* is_pub) {
    if (token_keyword(source, start, RUST_KW_Pub)) {
        *is_pub = true;
        ++start;
        if (start < end && token_is(source, start, RUST_TOK_OpenParen))
            start = partner(source.tokens, start) + 1;
    }
    return start;
}

typedef struct { size_t end; bool found; } FirstRange;

static void first_range(void* opaque, size_t start, size_t end) {
    (void)start;
    FirstRange* first = opaque;
    if (!first->found) {
        first->end = end;
        first->found = true;
    }
}

RustIndexMemberList rust_index_members(RustIndexTokens source, size_t start, size_t end, bool variants) {
    RustIndexMemberList members = ARRAY_INIT;
    typedef ARRAY(StrView) Docs;
    Docs docs = ARRAY_INIT;
    for (size_t i = start; i < end;) {
        array_clear(&docs);
        while (i < end) {
            if (token_is(source, i, RUST_TOK_DocComment)) {
                array_push(&docs, token_symbol(source, token_at(source, i)));
                ++i;
            } else if (token_is(source, i, RUST_TOK_Pound) && token_is(source, i + 1, RUST_TOK_OpenBracket)) {
                i = partner(source.tokens, i + 1) + 1;
            } else {
                break;
            }
        }
        FirstRange first = {.end = end};
        rust_index_split_commas(source.tokens, i, end, first_range, &first);
        size_t member_start = i;
        bool is_pub = variants;
        if (!variants) i = rust_index_skip_visibility(source, i, first.end, &is_pub);
        if (token_is(source, i, RUST_TOK_Ident) && (variants || token_is(source, i + 1, RUST_TOK_Colon))) {
            RustIndexMember member = {
                .name = i, .start = member_start, .end = first.end - 1, .is_pub = is_pub,
                .signature = collapsed_tokens(source, member_start, first.end),
                .documentation = rust_index_documentation(docs.items, docs.len),
            };
            if (!variants) member.type = collapsed_tokens(source, i + 2, first.end);
            array_push(&members, member);
        }
        i = first.end + 1;
    }
    array_free(&docs);
    return members;
}

void rust_index_members_free(RustIndexMemberList* members) {
    for (size_t i = 0; i < members->len; ++i) {
        RustIndexMember* member = &members->items[i];
        str_free(&member->type);
        str_free(&member->signature);
        str_free(&member->documentation);
    }
    array_free(members);
}

static bool qualifier_before(RustIndexTokens source, size_t index, const RustLexKeyword* options, size_t count) {
    for (size_t i = 0; i < count; ++i)
        if (token_keyword(source, index, options[i])) return true;
    return false;
}

size_t rust_index_skip_qualifiers(RustIndexTokens source, size_t start, bool* foreign_block) {
    static const RustLexKeyword after_const[] = {RUST_KW_Fn, RUST_KW_Unsafe, RUST_KW_Async, RUST_KW_Extern};
    static const RustLexKeyword after_default[] = {
        RUST_KW_Fn, RUST_KW_Type, RUST_KW_Const, RUST_KW_Unsafe, RUST_KW_Async, RUST_KW_Impl,
    };
    *foreign_block = false;
    size_t i = start;
    for (;;) {
        if ((token_keyword(source, i, RUST_KW_Const) &&
             qualifier_before(source, i + 1, after_const, sizeof(after_const) / sizeof(*after_const))) ||
            token_keyword(source, i, RUST_KW_Async) ||
            (token_keyword(source, i, RUST_KW_Unsafe) && !token_is(source, i + 1, RUST_TOK_OpenBrace)) ||
            token_keyword(source, i, RUST_KW_Safe) ||
            (token_keyword(source, i, RUST_KW_Auto) && token_keyword(source, i + 1, RUST_KW_Trait)) ||
            (token_keyword(source, i, RUST_KW_Default) &&
             qualifier_before(source, i + 1, after_default, sizeof(after_default) / sizeof(*after_default)))) {
            ++i;
        } else if (token_keyword(source, i, RUST_KW_Extern) && !token_keyword(source, i + 1, RUST_KW_Crate)) {
            ++i;
            if (token_is(source, i, RUST_TOK_Literal)) ++i;
            if (token_is(source, i, RUST_TOK_OpenBrace)) {
                *foreign_block = true;
                return i;
            }
        } else {
            return i;
        }
    }
}

RustIndexDeclStatus rust_index_named_decl(RustIndexTokens source, size_t start, size_t end,
                                         RustIndexDeclaration* decl) {
    if (!token_is(source, start + 1, RUST_TOK_Ident)) return RUST_INDEX_NOT_DECL;
    const RustLexCookedToken* token = token_at(source, start);
    if (token->kind != RUST_TOK_Ident || token->raw) return RUST_INDEX_NOT_DECL;
    *decl = (RustIndexDeclaration){.name = start + 1};
    switch (token->keyword) {
    case RUST_KW_Fn: decl->kind = RUST_INDEX_Fn; break;
    case RUST_KW_Struct: decl->kind = RUST_INDEX_Struct; break;
    case RUST_KW_Union: decl->kind = RUST_INDEX_Union; break;
    case RUST_KW_Enum: decl->kind = RUST_INDEX_Enum; break;
    case RUST_KW_Trait: decl->kind = RUST_INDEX_Trait; break;
    default: return RUST_INDEX_NOT_DECL;
    }

    size_t i = start + 2;
    if (token_is(source, i, RUST_TOK_Lt)) {
        decl->generics_start = i;
        i = rust_index_skip_angles(source.tokens, i, end);
        decl->generics_end = i;
    }
    if (decl->kind == RUST_INDEX_Fn) {
        if (!token_is(source, i, RUST_TOK_OpenParen)) {
            decl->next = i;
            return RUST_INDEX_INCOMPLETE_DECL;
        }
        decl->params_start = i + 1;
        decl->params_end = partner(source.tokens, i);
        i = decl->params_end + 1;
        if (token_is(source, i, RUST_TOK_RArrow)) {
            decl->return_start = ++i;
            while (i < end && !token_is(source, i, RUST_TOK_OpenBrace) && !token_is(source, i, RUST_TOK_Semi) &&
                   !token_keyword(source, i, RUST_KW_Where)) {
                if (token_is(source, i, RUST_TOK_OpenParen) || token_is(source, i, RUST_TOK_OpenBracket))
                    i = partner(source.tokens, i);
                ++i;
            }
            decl->return_end = i;
        }
    }

    bool tuple_possible = decl->kind == RUST_INDEX_Struct || decl->kind == RUST_INDEX_Union;
    decl->body = rust_index_to_body(source.tokens, i, end, tuple_possible);
    decl->last = decl->body;
    decl->signature_end = decl->body < end ? token_at(source, decl->body)->lo : token_at(source, end - 1)->hi;
    if (decl->body < end) {
        if (tuple_possible && token_is(source, decl->body, RUST_TOK_OpenParen)) {
            decl->last = rust_index_to_semi(source.tokens, decl->body, end);
            decl->signature_end = token_at(source, partner(source.tokens, decl->body))->hi;
        } else if (token_is(source, decl->body, RUST_TOK_OpenBrace)) {
            decl->last = partner(source.tokens, decl->body);
            decl->braced = true;
        }
    }
    decl->next = decl->last + 1;
    return RUST_INDEX_DECL;
}

static RustIndexOtherDeclaration impl_decl(RustIndexTokens source, size_t start, size_t end) {
    size_t first = start + 1;
    if (token_is(source, first, RUST_TOK_Lt))
        first = rust_index_skip_angles(source.tokens, first, end);
    size_t body = rust_index_to_body(source.tokens, first, end, false);
    size_t for_token = body, where_token = body;
    for (size_t i = first; i < body; ++i) {
        if (token_is(source, i, RUST_TOK_Lt)) {
            i = rust_index_skip_angles(source.tokens, i, body) - 1;
            continue;
        }
        if (token_is(source, i, RUST_TOK_OpenParen) || token_is(source, i, RUST_TOK_OpenBracket)) {
            i = partner(source.tokens, i);
            continue;
        }
        if (for_token == body && token_keyword(source, i, RUST_KW_For)) for_token = i;
        if (token_keyword(source, i, RUST_KW_Where)) {
            where_token = i;
            break;
        }
    }
    bool braced = body < end && token_is(source, body, RUST_TOK_OpenBrace);
    RustIndexOtherDeclaration decl = {
        .kind = RUST_INDEX_Impl, .name = source.count, .body = body, .braced = braced,
        .last = braced ? partner(source.tokens, body) : body,
        .signature_end = body < end ? token_at(source, body)->lo : token_at(source, end - 1)->hi,
    };
    if (for_token < where_token) {
        size_t trait_start = first + (size_t)token_is(source, first, RUST_TOK_Bang);
        decl.trait_name = rust_index_type_head(source, trait_start, for_token);
        decl.self_name = rust_index_type_head(source, for_token + 1, where_token);
    } else {
        decl.self_name = rust_index_type_head(source, first, where_token);
    }
    return decl;
}

RustIndexOtherDeclaration rust_index_other_decl(RustIndexTokens source, size_t start, size_t end) {
    const RustLexCookedToken* token = token_at(source, start);
    RustIndexOtherDeclaration decl = {.kind = RUST_INDEX_SKIP, .last = start};
    if (token_keyword(source, start, RUST_KW_Impl)) return impl_decl(source, start, end);
    if (token_keyword(source, start, RUST_KW_Mod) && token_is(source, start + 1, RUST_TOK_Ident)) {
        decl.kind = RUST_INDEX_Module;
        decl.name = start + 1;
        decl.body = start + 2;
        decl.braced = token_is(source, decl.body, RUST_TOK_OpenBrace);
        decl.last = decl.braced ? partner(source.tokens, decl.body) : rust_index_to_semi(source.tokens, start, end);
        decl.signature_end = decl.braced ? decl.body : decl.last;
    } else if ((token_keyword(source, start, RUST_KW_Const) || token_keyword(source, start, RUST_KW_Static)) &&
               start + 1 < end) {
        decl.last = rust_index_to_semi(source.tokens, start, end);
        decl.name = start + 1 + (size_t)token_keyword(source, start + 1, RUST_KW_Mut);
        if (token_is(source, decl.name, RUST_TOK_Ident)) {
            decl.kind = token->keyword == RUST_KW_Static ? RUST_INDEX_Static : RUST_INDEX_Const;
            size_t eq = decl.last;
            for (size_t i = decl.name + 1; i < decl.last; ++i) {
                RustLexTokenKind kind = token_at(source, i)->kind;
                if (is_open(kind)) i = partner(source.tokens, i);
                else if (kind == RUST_TOK_Eq) {
                    eq = i;
                    break;
                }
            }
            if (token_is(source, decl.name + 1, RUST_TOK_Colon)) {
                decl.type_start = decl.name + 2;
                decl.type_end = eq;
            }
            decl.signature_end = eq;
        }
    } else if (token_keyword(source, start, RUST_KW_Type) && token_is(source, start + 1, RUST_TOK_Ident)) {
        decl.kind = RUST_INDEX_TypeAlias;
        decl.name = start + 1;
        decl.last = rust_index_to_semi(source.tokens, start, end);
        decl.signature_end = decl.last;
        size_t i = start + 2;
        if (token_is(source, i, RUST_TOK_Lt)) {
            decl.generics_start = i;
            i = rust_index_skip_angles(source.tokens, i, decl.last);
            decl.generics_end = i;
        }
        for (; i < decl.last; ++i) {
            if (!token_is(source, i, RUST_TOK_Eq)) continue;
            decl.type_start = i + 1;
            decl.type_end = decl.last;
            for (size_t w = i + 1; w < decl.last; ++w)
                if (token_keyword(source, w, RUST_KW_Where)) decl.type_end = w;
            break;
        }
    } else if (token_keyword(source, start, RUST_KW_Use)) {
        decl.kind = RUST_INDEX_USE;
        decl.last = rust_index_to_semi(source.tokens, start, end);
    } else if (token_keyword(source, start, RUST_KW_Extern) && token_keyword(source, start + 1, RUST_KW_Crate)) {
        decl.last = rust_index_to_semi(source.tokens, start, end);
    } else if (token_keyword(source, start, RUST_KW_MacroRules) && token_is(source, start + 1, RUST_TOK_Bang) &&
               token_is(source, start + 2, RUST_TOK_Ident)) {
        decl.kind = RUST_INDEX_Macro;
        decl.name = start + 2;
        decl.last = start + 3;
        if (decl.last < end && is_open(token_at(source, decl.last)->kind)) {
            decl.last = partner(source.tokens, decl.last);
            if (token_is(source, decl.last + 1, RUST_TOK_Semi)) ++decl.last;
        }
    } else if (token->kind == RUST_TOK_Ident && token_is(source, start + 1, RUST_TOK_Bang)) {
        decl.last = start + 2;
        if (token_is(source, decl.last, RUST_TOK_Ident)) ++decl.last;
        if (decl.last < end && is_open(token_at(source, decl.last)->kind)) decl.last = partner(source.tokens, decl.last);
        if (token_is(source, decl.last + 1, RUST_TOK_Semi)) ++decl.last;
    } else if (is_open(token->kind)) {
        decl.last = partner(source.tokens, start);
    }
    return decl;
}

typedef ARRAY(StrView) DocLines;

typedef struct {
    StrView module, owner, trait;
    bool in_trait;
    int depth;
} ItemContext;

typedef struct {
    RustIndexTokens source;
    RustIndexedFile* file;
    const uint32_t* lines;
    size_t line_count;
} FileExtractor;

static size_t line_at(const FileExtractor* extractor, uint32_t pos) {
    return rust_lex_line_at(extractor->lines, extractor->line_count, pos);
}

static void item_position(const FileExtractor* extractor, RustIndexedItem* item, size_t token) {
    uint32_t pos = token_at(extractor->source, token)->lo;
    size_t line = line_at(extractor, pos);
    item->line = (int)line;
    item->col = (int)(pos - extractor->lines[line]);
}

static RustIndexedItem* add_item(FileExtractor* extractor, unsigned kind, size_t name, size_t start, size_t end,
                                 ItemContext context, bool public, const DocLines* docs) {
    RustIndexTokens source = extractor->source;
    RustIndexedItem item = {
        .kind = kind, .owner = str_from(context.owner), .trait = str_from(context.trait),
        .module = str_from(context.module), .depth = context.depth,
        .is_pub = public || context.in_trait || context.trait.len != 0,
    };
    if (name < source.count) {
        item.name = str_from(token_symbol(source, token_at(source, name)));
        item_position(extractor, &item, name);
    }
    item.start_line = (int)line_at(extractor, token_at(source, start)->lo);
    size_t last = source.count ? source.count - 1 : 0;
    item.end_line = (int)line_at(extractor, token_at(source, end < last ? end : last)->hi);
    if (docs) item.doc = rust_index_documentation(docs->items, docs->len);
    RustIndexedItems* items = &extractor->file->items;
    array_push(items, item);
    return &array_last(items);
}

static Str header_text(RustIndexTokens source, uint32_t start, uint32_t end) {
    if (end <= start) return (Str)STR_INIT;
    StrView text = sv_sub(source.text, start, end - start);
    Str out = str_from(text);
    str_truncate(&out, rust_index_collapse(text.ptr, text.len, out.ptr));
    if (out.len && out.ptr[out.len - 1] == ',') str_truncate(&out, out.len - 1);
    return out;
}

static void add_members(FileExtractor* extractor, size_t start, size_t end, StrView owner,
                        ItemContext context, bool variants) {
    context.owner = owner;
    context.trait = (StrView){0};
    if (!variants) context.in_trait = false;
    ++context.depth;
    RustIndexMemberList list = rust_index_members(extractor->source, start, end, variants);
    for (size_t i = 0; i < list.len; ++i) {
        RustIndexMember* member = &list.items[i];
        RustIndexedItem* item = add_item(extractor, variants ? RUST_INDEX_Variant : RUST_INDEX_Field,
                                         member->name, member->start, member->end, context, member->is_pub, NULL);
        item->type = variants ? str_from(owner) : member->type;
        item->signature = member->signature;
        item->doc = member->documentation;
        member->type = member->signature = member->documentation = (Str)STR_INIT;
    }
    rust_index_members_free(&list);
}

static size_t collect_docs(FileExtractor* extractor, size_t start, size_t end, ItemContext context, DocLines* docs) {
    RustIndexTokens source = extractor->source;
    size_t i = start;
    while (i < end) {
        const RustLexCookedToken* token = token_at(source, i);
        if (token->kind == RUST_TOK_DocComment) {
            StrView text = token_symbol(source, token);
            if (token->doc == RAW_DOC_INNER) {
                if (context.depth == 0 && context.owner.len == 0) {
                    Str* module_doc = &extractor->file->module_doc;
                    if (module_doc->len) str_push(module_doc, '\n');
                    if (text.len && text.ptr[0] == ' ') text = sv_tail(text, 1);
                    str_append(module_doc, text);
                }
            } else {
                array_push(docs, text);
            }
            ++i;
            continue;
        }
        if (token->kind == RUST_TOK_Pound) {
            size_t open = i + 1;
            if (token_is(source, open, RUST_TOK_Bang)) ++open;
            if (token_is(source, open, RUST_TOK_OpenBracket)) {
                if (token_is(source, open + 1, RUST_TOK_Ident) &&
                    sv_eq_cstr(token_symbol(source, token_at(source, open + 1)), "doc") &&
                    token_is(source, open + 2, RUST_TOK_Eq) && token_is(source, open + 3, RUST_TOK_Literal))
                    array_push(docs, token_symbol(source, token_at(source, open + 3)));
                i = partner(source.tokens, open) + 1;
                continue;
            }
        }
        break;
    }
    return i;
}

static void extract_items(FileExtractor* extractor, size_t start, size_t end, ItemContext context);

static void add_named(FileExtractor* extractor, const RustIndexDeclaration* decl, size_t start,
                      ItemContext context, bool public, const DocLines* docs) {
    RustIndexTokens source = extractor->source;
    unsigned kind = decl->kind;
    if (kind == RUST_INDEX_Fn && context.owner.len) kind = RUST_INDEX_AssocFn;
    RustIndexedItem* item = add_item(extractor, kind, decl->name, start, decl->last, context, public, docs);
    if (decl->generics_start != decl->generics_end)
        item->generics = rust_index_generic_names(source, decl->generics_start, decl->generics_end);
    item->signature = header_text(source, token_at(source, start)->lo, decl->signature_end);
    if (decl->kind == RUST_INDEX_Fn) {
        item->params = rust_index_parameters(source, decl->params_start, decl->params_end);
        if (item->params.has_self && context.owner.len) item->kind = RUST_INDEX_Method;
        if (decl->return_start) item->type = collapsed_tokens(source, decl->return_start, decl->return_end);
    } else if (decl->braced) {
        StrView name = str_view(&item->name);
        if (kind == RUST_INDEX_Trait) {
            ItemContext inner = context;
            inner.owner = inner.trait = name;
            inner.in_trait = true;
            ++inner.depth;
            extract_items(extractor, decl->body + 1, decl->last, inner);
        } else {
            add_members(extractor, decl->body + 1, decl->last, name, context, kind == RUST_INDEX_Enum);
        }
    }
}

static void add_other(FileExtractor* extractor, const RustIndexOtherDeclaration* decl, size_t start, size_t head,
                       ItemContext context, bool public, const DocLines* docs) {
    RustIndexTokens source = extractor->source;
    unsigned kind = decl->kind;
    if (kind == RUST_INDEX_SKIP) return;
    if (kind == RUST_INDEX_USE) {
        if (!context.owner.len)
            rust_index_imports_add(&extractor->file->imports, source, head + 1, decl->last);
        return;
    }
    if (context.owner.len && (kind == RUST_INDEX_Static || kind == RUST_INDEX_Const)) kind = RUST_INDEX_AssocConst;
    if (context.owner.len && kind == RUST_INDEX_TypeAlias) kind = RUST_INDEX_AssocType;
    RustIndexedItem* item = add_item(extractor, kind, decl->name, start, decl->last, context,
                                     kind == RUST_INDEX_Macro || (kind != RUST_INDEX_Impl && public), docs);
    if (kind == RUST_INDEX_Impl) {
        item->name = str_from(decl->self_name);
        str_free(&item->trait);
        item->trait = str_from(decl->trait_name);
        str_clear(&item->owner);
        item_position(extractor, item, head);
        item->signature = header_text(source, token_at(source, head)->lo, (uint32_t)decl->signature_end);
        if (decl->braced && decl->self_name.len) {
            ItemContext inner = context;
            inner.owner = decl->self_name;
            inner.trait = decl->trait_name;
            inner.in_trait = false;
            ++inner.depth;
            extract_items(extractor, decl->body + 1, decl->last, inner);
        }
    } else if (kind == RUST_INDEX_Macro) {
        item->signature = str_from_cstr("macro_rules! ");
        str_append(&item->signature, str_view(&item->name));
    } else {
        item->signature = collapsed_tokens(source, start, decl->signature_end);
        if (decl->type_start) item->type = collapsed_tokens(source, decl->type_start, decl->type_end);
        if (decl->generics_start != decl->generics_end)
            item->generics = rust_index_generic_names(source, decl->generics_start, decl->generics_end);
        if (kind == RUST_INDEX_Module && decl->braced) {
            Str module = str_from(context.module);
            if (module.len) str_append_cstr(&module, "::");
            str_append(&module, str_view(&item->name));
            ItemContext inner = {.module = str_view(&module), .depth = context.depth + 1};
            extract_items(extractor, decl->body + 1, decl->last, inner);
            str_free(&module);
        }
    }
}

static void extract_items(FileExtractor* extractor, size_t start, size_t end, ItemContext context) {
    RustIndexTokens source = extractor->source;
    DocLines docs = ARRAY_INIT;
    for (size_t i = start; i < end;) {
        array_clear(&docs);
        i = collect_docs(extractor, i, end, context, &docs);
        if (i >= end) break;
        size_t item_start = i;
        bool public = false, foreign;
        i = rust_index_skip_visibility(source, i, end, &public);
        i = rust_index_skip_qualifiers(source, i, &foreign);
        if (foreign) {
            size_t close = partner(source.tokens, i);
            extract_items(extractor, i + 1, close, context);
            i = close + 1;
            continue;
        }
        if (i >= end) break;
        RustIndexDeclaration named;
        RustIndexDeclStatus status = rust_index_named_decl(source, i, end, &named);
        if (status != RUST_INDEX_NOT_DECL) {
            if (status == RUST_INDEX_DECL) add_named(extractor, &named, item_start, context, public, &docs);
            i = named.next;
        } else {
            RustIndexOtherDeclaration other = rust_index_other_decl(source, i, end);
            add_other(extractor, &other, item_start, i, context, public, &docs);
            i = other.last + 1;
        }
    }
    array_free(&docs);
}

bool rust_index_extract_file(StrView text, StrView path, StrView crate, StrView module, RustIndexedFile* file) {
    *file = (RustIndexedFile){0};
    RustLexStream stream;
    if (!rust_lex_stream(text.ptr, text.len, RUST_EDITION_E2021, true, &stream)) return false;
    file->path = str_from(path);
    file->crate = str_from(crate);
    file->module = str_from(module.len ? module : crate);
    rust_index_imports_init(&file->imports);
    size_t line_count = rust_lex_line_starts(text.ptr, text.len, true, NULL);
    uint32_t* lines = xmalloc(xmul(line_count, sizeof(*lines)));
    rust_lex_line_starts(text.ptr, text.len, true, lines);
    FileExtractor extractor = {{stream.tokens, stream.token_count - 1, text}, file, lines, line_count};
    extract_items(&extractor, 0, extractor.source.count, (ItemContext){.module = str_view(&file->module)});
    free(lines);
    rust_lex_stream_free(&stream);
    return true;
}

void rust_index_file_free(RustIndexedFile* file) {
    for (size_t i = 0; i < file->items.len; ++i) {
        RustIndexedItem* item = &file->items.items[i];
        str_free(&item->name);
        str_free(&item->owner);
        str_free(&item->trait);
        str_free(&item->module);
        str_free(&item->signature);
        str_free(&item->doc);
        str_free(&item->type);
        rust_index_parameters_free(&item->params);
        strlist_free(&item->generics);
    }
    array_free(&file->items);
    rust_index_imports_free(&file->imports);
    str_free(&file->path);
    str_free(&file->crate);
    str_free(&file->module);
    str_free(&file->module_doc);
}
