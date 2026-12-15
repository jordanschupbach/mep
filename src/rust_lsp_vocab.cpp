// Compatibility adapters for the C standard-library vocabulary.
#include "rust_lsp_vocab.h"

#include "base/cxx_shim.h"
#include "rust_lsp_vocab_query.h"
#include <type_traits>

namespace {

template<class Array>
auto Take(Array values) {
    using Item = std::remove_reference_t<decltype(values.items[0])>;
    std::vector<Item> result;
    if (values.len) result.assign(values.items, values.items + values.len);
    array_free(&values);
    return result;
}

std::vector<const RustVocabEntry *> All(const RustVocabEntry *entries, size_t count) {
    std::vector<const RustVocabEntry *> result;
    result.reserve(count);
    for (size_t i = 0; i < count; ++i) result.push_back(&entries[i]);
    return result;
}

}  // namespace

std::string RustVocabCanonicalPath(std::string_view path) {
    Str result = rust_vocab_canonical_path(mepc::sv(path));
    return mepc::take_std(result);
}

const RustVocabEntry *RustVocabFind(std::string_view path) { return rust_vocab_find(mepc::sv(path)); }

std::vector<const RustVocabEntry *> RustVocabFindAll(std::string_view path) {
    return Take(rust_vocab_find_all(mepc::sv(path)));
}

const RustVocabEntry *RustVocabFindMember(std::string_view owner, std::string_view name) {
    return rust_vocab_find_member(mepc::sv(owner), mepc::sv(name));
}

std::vector<RustVocabModuleMember> RustVocabModuleMembers(std::string_view module) {
    RustModuleMembers values = rust_vocab_module_members(mepc::sv(module));
    std::vector<RustVocabModuleMember> result;
    result.reserve(values.len);
    for (size_t i = 0; i < values.len; ++i) {
        result.push_back({mepc::view(values.items[i].name), values.items[i].entry});
    }
    array_free(&values);
    return result;
}

std::vector<const RustVocabEntry *> RustVocabOwnMembers(std::string_view owner) {
    return Take(rust_vocab_own_members(mepc::sv(owner)));
}

std::vector<RustVocabMemberRef> RustVocabTypeMembers(std::string_view type, bool include_blanket) {
    RustMemberRefs values = rust_vocab_type_members(mepc::sv(type), include_blanket);
    std::vector<RustVocabMemberRef> result;
    result.reserve(values.len);
    for (size_t i = 0; i < values.len; ++i) {
        result.push_back({values.items[i].entry, values.items[i].via});
    }
    array_free(&values);
    return result;
}

std::vector<const RustVocabImpl *> RustVocabImpls(std::string_view type) {
    return Take(rust_vocab_impls(mepc::sv(type)));
}

std::vector<const RustVocabImpl *> RustVocabImplementors(std::string_view trait) {
    return Take(rust_vocab_implementors(mepc::sv(trait)));
}

bool RustVocabImplements(std::string_view type, std::string_view trait) {
    return rust_vocab_implements(mepc::sv(type), mepc::sv(trait));
}

std::string_view RustVocabDerefTarget(std::string_view type) {
    return mepc::view(rust_vocab_deref_target(mepc::sv(type)));
}

std::vector<std::string_view> RustVocabSupertraits(std::string_view trait) {
    RustSupertraits values = rust_vocab_supertraits(mepc::sv(trait));
    std::vector<std::string_view> result;
    result.reserve(values.len);
    for (size_t i = 0; i < values.len; ++i) result.push_back(mepc::view(values.items[i]));
    array_free(&values);
    return result;
}

std::vector<const RustVocabPreludeName *> RustVocabPrelude(int edition) {
    return Take(rust_vocab_prelude({}, edition));
}

std::vector<const RustVocabPreludeName *> RustVocabPreludeFind(std::string_view name, int edition) {
    if (name.empty()) return {};
    return Take(rust_vocab_prelude(mepc::sv(name), edition));
}

const RustVocabEntry *RustVocabKeyword(std::string_view name) {
    return rust_vocab_named_entry(kRustVocabKeywords, kRustVocabKeywordCount, mepc::sv(name));
}

std::vector<const RustVocabEntry *> RustVocabKeywords() { return All(kRustVocabKeywords, kRustVocabKeywordCount); }

const RustVocabEntry *RustVocabAttribute(std::string_view name) {
    return rust_vocab_named_entry(kRustVocabAttributes, kRustVocabAttributeCount, mepc::sv(name));
}

std::vector<const RustVocabEntry *> RustVocabAttributes() { return All(kRustVocabAttributes, kRustVocabAttributeCount); }

const RustVocabEntry *RustVocabMacro(std::string_view name) { return rust_vocab_macro(mepc::sv(name)); }

std::vector<const RustVocabEntry *> RustVocabMacros() { return Take(rust_vocab_macros()); }

const char *RustVocabKindName(RustVocabKind kind) { return rust_vocab_kind_name(kind); }

size_t RustVocabSize() { return kRustVocabCount; }

const RustVocabEntry &RustVocabAt(size_t i) { return kRustVocab[i]; }
