#include "rust_lsp_vocab_query.h"

#include "base/map.h"

#include <stdlib.h>

typedef struct { const RustVocabEntry *begin, *end; } EntrySpan;

static EntrySpan entries(StrView path, StrView name) {
    const RustVocabEntry *lo = rust_vocab_lower_bound(path, name);
    const RustVocabEntry *hi = lo;
    while (hi != kRustVocab + kRustVocabCount && sv_eq_cstr(path, hi->path) && sv_eq_cstr(name, hi->name)) ++hi;
    return (EntrySpan){lo, hi};
}

static const RustVocabEntry *prefer_non_macro(EntrySpan span) {
    for (const RustVocabEntry *it = span.begin; it < span.end; ++it) {
        if (it->kind != RUST_VOCAB_MACRO && it->kind != RUST_VOCAB_DERIVE && it->kind != RUST_VOCAB_ATTRIBUTE) return it;
    }
    return span.begin != span.end ? span.begin : NULL;
}

static Str owner_path(StrView path) {
    Str owner = {0}, member = {0};
    if (!rust_vocab_resolve(path, &owner, &member) || member.len) str_free(&owner);
    str_free(&member);
    return owner;
}

Str rust_vocab_canonical_path(StrView path) {
    Str owner = {0}, name = {0};
    if (rust_vocab_resolve(path, &owner, &name) && name.len) {
        str_append_cstr(&owner, "::");
        str_append(&owner, str_view(&name));
    }
    str_free(&name);
    return owner;
}

const RustVocabEntry *rust_vocab_find(StrView path) {
    Str owner = {0}, member = {0};
    const RustVocabEntry *result = NULL;
    if (rust_vocab_resolve(path, &owner, &member)) {
        EntrySpan span = entries(str_view(&owner), str_view(&member));
        result = member.len ? (span.begin != span.end ? span.begin : NULL) : prefer_non_macro(span);
    }
    str_free(&owner);
    str_free(&member);
    return result;
}

RustEntries rust_vocab_find_all(StrView path) {
    RustEntries result = {0};
    Str owner = {0}, member = {0};
    if (rust_vocab_resolve(path, &owner, &member)) {
        EntrySpan span = entries(str_view(&owner), str_view(&member));
        for (const RustVocabEntry *it = span.begin; it < span.end; ++it) array_push(&result, it);
    }
    str_free(&owner);
    str_free(&member);
    return result;
}

const RustVocabEntry *rust_vocab_find_member(StrView owner, StrView name) {
    if (!name.len) return NULL;
    Str path = owner_path(owner);
    EntrySpan span = entries(str_view(&path), name);
    str_free(&path);
    return span.begin != span.end ? span.begin : NULL;
}

static int module_order(const void *a, const void *b) {
    const RustModuleMember *left = a, *right = b;
    int result = sv_cmp(left->name, right->name);
    if (result) return result;
    return (left->entry > right->entry) - (left->entry < right->entry);
}

static size_t alias_lower_bound(StrView key) {
    size_t lo = 0, hi = kRustVocabAliasCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(kRustVocabAliases[mid].alias), key) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

RustModuleMembers rust_vocab_module_members(StrView module) {
    RustModuleMembers result = {0};
    Str path = owner_path(module);
    const RustVocabEntry *item = prefer_non_macro(entries(str_view(&path), (StrView){0}));
    if (!item || item->kind != RUST_VOCAB_MODULE) {
        str_free(&path);
        return result;
    }
    str_append_cstr(&path, "::");
    StrView prefix = str_view(&path);
    for (const RustVocabEntry *it = rust_vocab_lower_bound(prefix, (StrView){0}); it != kRustVocab + kRustVocabCount; ++it) {
        StrView symbol = sv_from_cstr(it->path);
        if (!sv_starts_with(symbol, prefix)) break;
        StrView rest = sv_tail(symbol, prefix.len);
        if (*it->name || sv_find(rest, SV_LIT("::"), 0) != SV_NPOS) continue;
        RustModuleMember member = {rest, it};
        array_push(&result, member);
    }
    for (size_t i = alias_lower_bound(prefix); i < kRustVocabAliasCount; ++i) {
        const RustVocabAlias *alias = &kRustVocabAliases[i];
        StrView symbol = sv_from_cstr(alias->alias);
        if (!sv_starts_with(symbol, prefix)) break;
        StrView rest = sv_tail(symbol, prefix.len);
        if (sv_find(rest, SV_LIT("::"), 0) != SV_NPOS) continue;
        EntrySpan span = entries(sv_from_cstr(alias->canonical), sv_from_cstr(alias->member));
        for (const RustVocabEntry *it = span.begin; it < span.end; ++it) {
            RustModuleMember member = {rest, it};
            array_push(&result, member);
        }
    }
    str_free(&path);
    if (result.len > 1) qsort(result.items, result.len, sizeof(*result.items), module_order);
    size_t unique = 0;
    for (size_t i = 0; i < result.len; ++i) {
        if (!unique || module_order(&result.items[unique - 1], &result.items[i])) result.items[unique++] = result.items[i];
    }
    result.len = unique;
    return result;
}

RustEntries rust_vocab_own_members(StrView owner) {
    RustEntries result = {0};
    Str path = owner_path(owner);
    if (path.len) {
        StrView canonical = str_view(&path);
        const RustVocabEntry *it = rust_vocab_lower_bound(canonical, (StrView){0});
        for (; it != kRustVocab + kRustVocabCount && sv_eq_cstr(canonical, it->path); ++it) {
            if (*it->name) array_push(&result, it);
        }
    }
    str_free(&path);
    return result;
}

RustImpls rust_vocab_impls(StrView type) {
    RustImpls result = {0};
    Str path = owner_path(type);
    if (path.len) {
        StrView canonical = str_view(&path);
        size_t lo = 0, hi = kRustVocabImplCount;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (sv_cmp(sv_from_cstr(kRustVocabImpls[mid].type), canonical) < 0) lo = mid + 1;
            else hi = mid;
        }
        for (; lo < kRustVocabImplCount && sv_eq_cstr(canonical, kRustVocabImpls[lo].type); ++lo) {
            array_push(&result, &kRustVocabImpls[lo]);
        }
    }
    str_free(&path);
    return result;
}

RustImpls rust_vocab_implementors(StrView trait) {
    RustImpls result = {0};
    Str path = owner_path(trait);
    if (path.len) {
        for (size_t i = 0; i < kRustVocabImplCount; ++i) {
            if (sv_eq_cstr(str_view(&path), kRustVocabImpls[i].trait)) array_push(&result, &kRustVocabImpls[i]);
        }
    }
    str_free(&path);
    return result;
}

bool rust_vocab_implements(StrView type, StrView trait) {
    Str path = rust_vocab_canonical_path(trait);
    bool found = false;
    if (path.len) {
        RustImpls impls = rust_vocab_impls(type);
        for (size_t i = 0; i < impls.len && !found; ++i) {
            found = !impls.items[i]->negative && sv_eq_cstr(str_view(&path), impls.items[i]->trait);
        }
        array_free(&impls);
    }
    str_free(&path);
    return found;
}

StrView rust_vocab_deref_target(StrView type) {
    RustImpls impls = rust_vocab_impls(type);
    StrView result = {0};
    for (size_t i = 0; i < impls.len; ++i) {
        const RustVocabImpl *impl = impls.items[i];
        if (*impl->deref_target && sv_eq_cstr(SV_LIT("std::ops::Deref"), impl->trait)) {
            result = sv_from_cstr(impl->deref_target);
            break;
        }
    }
    array_free(&impls);
    return result;
}

RustSupertraits rust_vocab_supertraits(StrView trait) {
    RustSupertraits result = {0};
    Str path = rust_vocab_canonical_path(trait);
    for (size_t i = 0; i < kRustVocabSupertraitCount; ++i) {
        if (sv_eq_cstr(str_view(&path), kRustVocabSupertraits[i].trait)) {
            array_push(&result, sv_from_cstr(kRustVocabSupertraits[i].supertrait));
        }
    }
    str_free(&path);
    return result;
}

RustMemberRefs rust_vocab_type_members(StrView type, bool include_blanket) {
    RustMemberRefs result = {0};
    RustEntries own = rust_vocab_own_members(type);
    for (size_t i = 0; i < own.len; ++i) {
        RustMemberRef member = {own.items[i], NULL};
        array_push(&result, member);
    }
    array_free(&own);
    RustImpls impls = rust_vocab_impls(type);
    StrMap seen;
    strmap_init(&seen, sizeof(bool));
    for (size_t i = 0; i < impls.len; ++i) {
        const RustVocabImpl *impl = impls.items[i];
        if (impl->negative || (impl->blanket && !include_blanket)) continue;
        StrView trait = sv_from_cstr(impl->trait);
        bool added;
        strmap_put(&seen, trait, &added);
        if (!added) continue;
        const RustVocabEntry *it = rust_vocab_lower_bound(trait, (StrView){0});
        for (; it != kRustVocab + kRustVocabCount && sv_eq_cstr(trait, it->path); ++it) {
            if (*it->name) {
                RustMemberRef member = {it, impl};
                array_push(&result, member);
            }
        }
    }
    strmap_free(&seen);
    array_free(&impls);
    return result;
}

static unsigned char edition_bit(int edition) {
    switch (edition) {
    case 2015: return kRustEdition2015;
    case 2018: return kRustEdition2018;
    case 2021: return kRustEdition2021;
    case 2024: return kRustEdition2024;
    default: return edition > 2024 ? kRustEdition2024 : kRustEdition2015;
    }
}

RustPrelude rust_vocab_prelude(StrView name, int edition) {
    RustPrelude result = {0};
    unsigned char bit = edition_bit(edition);
    size_t lo = 0;
    if (name.ptr) {
        size_t hi = kRustVocabPreludeCount;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (sv_cmp(sv_from_cstr(kRustVocabPrelude[mid].name), name) < 0) lo = mid + 1;
            else hi = mid;
        }
    }
    for (; lo < kRustVocabPreludeCount; ++lo) {
        const RustVocabPreludeName *entry = &kRustVocabPrelude[lo];
        if (name.ptr && !sv_eq_cstr(name, entry->name)) break;
        if (entry->editions & bit) array_push(&result, entry);
    }
    return result;
}

static StrView last_segment(StrView path) {
    for (size_t i = path.len; i > 1; --i) {
        if (path.ptr[i - 2] == ':' && path.ptr[i - 1] == ':') return sv_tail(path, i);
    }
    return path;
}

const RustVocabEntry *rust_vocab_macro(StrView name) {
    if (name.len > 1 && name.ptr[name.len - 1] == '!') --name.len;
    Str path = str_from(SV_LIT("std::"));
    str_append(&path, name);
    EntrySpan span = entries(str_view(&path), (StrView){0});
    str_free(&path);
    for (const RustVocabEntry *it = span.begin; it < span.end; ++it) {
        if (it->kind == RUST_VOCAB_MACRO) return it;
    }
    for (size_t i = 0; i < kRustVocabCount; ++i) {
        const RustVocabEntry *entry = &kRustVocab[i];
        if (entry->kind == RUST_VOCAB_MACRO && sv_eq(last_segment(sv_from_cstr(entry->path)), name)) return entry;
    }
    return NULL;
}

RustEntries rust_vocab_macros(void) {
    RustEntries result = {0};
    for (size_t i = 0; i < kRustVocabCount; ++i) {
        if (kRustVocab[i].kind == RUST_VOCAB_MACRO) array_push(&result, &kRustVocab[i]);
    }
    return result;
}

const char *rust_vocab_kind_name(RustVocabKind kind) {
    switch (kind) {
        case RUST_VOCAB_MODULE: return "module";
        case RUST_VOCAB_STRUCT: return "struct";
        case RUST_VOCAB_ENUM: return "enum";
        case RUST_VOCAB_VARIANT: return "variant";
        case RUST_VOCAB_UNION: return "union";
        case RUST_VOCAB_TRAIT: return "trait";
        case RUST_VOCAB_FN: return "function";
        case RUST_VOCAB_METHOD: return "method";
        case RUST_VOCAB_ASSOC_FN: return "associated function";
        case RUST_VOCAB_ASSOC_CONST: return "associated constant";
        case RUST_VOCAB_ASSOC_TYPE: return "associated type";
        case RUST_VOCAB_CONST: return "constant";
        case RUST_VOCAB_STATIC: return "static";
        case RUST_VOCAB_TYPE_ALIAS: return "type alias";
        case RUST_VOCAB_MACRO: return "macro";
        case RUST_VOCAB_DERIVE: return "derive macro";
        case RUST_VOCAB_PRIMITIVE: return "primitive";
        case RUST_VOCAB_KEYWORD: return "keyword";
        case RUST_VOCAB_ATTRIBUTE: return "attribute";
        case RUST_VOCAB_FIELD: return "field";
    }
    return "item";
}

