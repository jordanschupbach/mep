#include "rust_lsp_vocab_lookup.h"

const RustVocabEntry *rust_vocab_lower_bound(StrView path, StrView name) {
    size_t lo = 0, hi = kRustVocabCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const RustVocabEntry *entry = &kRustVocab[mid];
        int cmp = sv_cmp(sv_from_cstr(entry->path), path);
        if (cmp < 0 || (!cmp && sv_cmp(sv_from_cstr(entry->name), name) < 0)) lo = mid + 1;
        else hi = mid;
    }
    return kRustVocab + lo;
}

const RustVocabAlias *rust_vocab_find_alias(StrView alias) {
    size_t lo = 0, hi = kRustVocabAliasCount;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(kRustVocabAliases[mid].alias), alias) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < kRustVocabAliasCount && sv_eq_cstr(alias, kRustVocabAliases[lo].alias) ?
           &kRustVocabAliases[lo] : NULL;
}

const RustVocabEntry *rust_vocab_named_entry(const RustVocabEntry *table, size_t count, StrView name) {
    size_t lo = 0, hi = count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (sv_cmp(sv_from_cstr(table[mid].name), name) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo < count && sv_eq_cstr(name, table[lo].name) ? &table[lo] : NULL;
}

static const RustVocabEntry *find_item(StrView path) {
    const RustVocabEntry *first = rust_vocab_lower_bound(path, (StrView){0});
    const RustVocabEntry *end = kRustVocab + kRustVocabCount;
    const RustVocabEntry *fallback = NULL;
    for (const RustVocabEntry *entry = first; entry != end && !*entry->name && sv_eq_cstr(path, entry->path); ++entry) {
        if (!fallback) fallback = entry;
        if (entry->kind != RUST_VOCAB_MACRO && entry->kind != RUST_VOCAB_DERIVE && entry->kind != RUST_VOCAB_ATTRIBUTE) {
            return entry;
        }
    }
    return fallback;
}

static StrView strip_prefix(StrView path) {
    if (sv_starts_with(path, SV_LIT("::"))) path = sv_tail(path, 2);
    if (sv_starts_with(path, SV_LIT("std::primitive::")) || sv_starts_with(path, SV_LIT("core::primitive::"))) {
        size_t prefix = sv_starts_with(path, SV_LIT("std::")) ? sizeof("std::primitive::") - 1 :
                                                               sizeof("core::primitive::") - 1;
        path = sv_tail(path, prefix);
    }
    return path;
}

static size_t last_separator(StrView path) {
    for (size_t i = path.len; i > 1; --i) {
        if (path.ptr[i - 1] == ':' && path.ptr[i - 2] == ':') return i - 2;
    }
    return SV_NPOS;
}

static bool supports_members(RustVocabKind kind) {
    return kind == RUST_VOCAB_STRUCT || kind == RUST_VOCAB_ENUM || kind == RUST_VOCAB_UNION ||
           kind == RUST_VOCAB_TRAIT || kind == RUST_VOCAB_PRIMITIVE || kind == RUST_VOCAB_TYPE_ALIAS;
}

static bool resolve(StrView path, Str *owner, Str *member, int depth) {
    path = strip_prefix(path);
    if (!path.len || depth > 8) return false;
    if (find_item(path)) {
        str_set(owner, path);
        str_clear(member);
        return true;
    }
    const RustVocabAlias *alias = rust_vocab_find_alias(path);
    if (alias) {
        str_set(owner, sv_from_cstr(alias->canonical));
        str_set(member, sv_from_cstr(alias->member));
        return true;
    }
    size_t sep = last_separator(path);
    if (sep == SV_NPOS) return false;
    Str prefix = {0}, prefix_member = {0};
    bool resolved = resolve(sv_sub(path, 0, sep), &prefix, &prefix_member, depth + 1);
    const RustVocabEntry *item = resolved && !prefix_member.len ? find_item(str_view(&prefix)) : NULL;
    StrView last = sv_tail(path, sep + 2);
    bool found = false;
    if (item && item->kind == RUST_VOCAB_MODULE) {
        str_append_cstr(&prefix, "::");
        str_append(&prefix, last);
        if (!sv_eq(str_view(&prefix), path)) found = resolve(str_view(&prefix), owner, member, depth + 1);
    } else if (item && supports_members(item->kind)) {
        str_set(owner, str_view(&prefix));
        str_set(member, last);
        found = true;
    }
    str_free(&prefix_member);
    str_free(&prefix);
    return found;
}

bool rust_vocab_resolve(StrView path, Str *owner, Str *member) {
    return resolve(path, owner, member, 0);
}
