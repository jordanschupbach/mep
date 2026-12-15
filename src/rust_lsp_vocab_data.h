#ifndef MEP_RUST_LSP_VOCAB_DATA_H
#define MEP_RUST_LSP_VOCAB_DATA_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
enum class RustVocabKind : char {
    Module = 'M',
    Struct = 's',
    Enum = 'e',
    Variant = 'v',
    Union = 'u',
    Trait = 't',
    Fn = 'f',          // free function
    Method = 'm',      // associated function with a self receiver (inherent or trait)
    AssocFn = 'a',     // associated function without self (Vec::new, String::from_utf8)
    AssocConst = 'C',  // i32::MAX
    AssocType = 'T',   // Iterator::Item
    Const = 'c',
    Static = 'S',
    TypeAlias = 'y',
    Macro = '!',       // println!, vec!, matches! (signature: the macro_rules arms)
    Derive = 'd',      // built-in derive macro: #[derive(Clone)]
    Primitive = 'p',
    Keyword = 'k',
    Attribute = '#',   // built-in attribute: #[derive], #[cfg], #[inline], #[test], ...
    Field = 'F',
};
extern "C" {
#else
typedef char RustVocabKind;
enum {
    RUST_VOCAB_MODULE = 'M',
    RUST_VOCAB_STRUCT = 's',
    RUST_VOCAB_ENUM = 'e',
    RUST_VOCAB_VARIANT = 'v',
    RUST_VOCAB_UNION = 'u',
    RUST_VOCAB_TRAIT = 't',
    RUST_VOCAB_FN = 'f',
    RUST_VOCAB_METHOD = 'm',
    RUST_VOCAB_ASSOC_FN = 'a',
    RUST_VOCAB_ASSOC_CONST = 'C',
    RUST_VOCAB_ASSOC_TYPE = 'T',
    RUST_VOCAB_CONST = 'c',
    RUST_VOCAB_STATIC = 'S',
    RUST_VOCAB_TYPE_ALIAS = 'y',
    RUST_VOCAB_MACRO = '!',
    RUST_VOCAB_DERIVE = 'd',
    RUST_VOCAB_PRIMITIVE = 'p',
    RUST_VOCAB_KEYWORD = 'k',
    RUST_VOCAB_ATTRIBUTE = '#',
    RUST_VOCAB_FIELD = 'F',
};
#endif

typedef struct RustVocabEntry {
    const char *path;       // canonical path of the item; for a member, of its owner type/trait/primitive
    const char *name;       // member name ("push", "Some", "MAX"); "" for the item itself
    RustVocabKind kind;
    const char *signature;  // declaration with the body dropped: "pub fn push(&mut self, value: T)"
    const char *doc;        // markdown: summary paragraph, then the first example when short
    const char *since;      // stable since ("1.0.0"); for keywords the edition that added them, or ""
    bool deprecated;
    bool in_prelude;        // item reachable unqualified: in an edition prelude, or a std root macro
} RustVocabEntry;

// Trait members appear under the trait's path (path = "std::iter::Iterator",
// name = "filter_map"); a type gets them through its RustVocabImpl rows.
typedef struct RustVocabImpl {
    const char *type;       // canonical path of the implementing type ("std::vec::Vec", "slice", "i32")
    const char *trait;      // canonical path of the trait ("std::iter::IntoIterator")
    const char *signature;  // impl header: "impl<T, A: Allocator> IntoIterator for Vec<T, A>"
    const char *assoc;      // associated types it sets: "Item = T; IntoIter = IntoIter<T, A>"
    const char *deref_target;  // for std::ops::Deref: the Target's path ("slice" for Vec); else ""
    bool blanket;           // from a blanket impl (impl<T: Display> ToString for T)
    bool negative;          // impl !Send for ...
} RustVocabImpl;

typedef struct RustVocabAlias {
    const char *alias;      // a non-canonical public path ("core::option::Option")
    const char *canonical;  // the canonical path it names
    const char *member;     // for a re-exported variant ("std::prelude::v1::Some"): its name; else ""
} RustVocabAlias;

enum { kRustEdition2015 = 1, kRustEdition2018 = 2, kRustEdition2021 = 4, kRustEdition2024 = 8 };

typedef struct RustVocabPreludeName {
    const char *name;       // "Vec", "Some", "println"
    const char *path;       // canonical path; a variant is "std::option::Option::Some"
    RustVocabKind kind;     // Trait and Derive both exist for Clone, Copy, ...
    unsigned char editions; // kRustEdition* bits
} RustVocabPreludeName;

typedef struct RustVocabSupertrait {
    const char *trait;
    const char *supertrait;
} RustVocabSupertrait;

extern const RustVocabEntry kRustVocab[];
extern const size_t kRustVocabCount;
extern const RustVocabAlias kRustVocabAliases[];
extern const size_t kRustVocabAliasCount;
extern const RustVocabImpl kRustVocabImpls[];
extern const size_t kRustVocabImplCount;
extern const RustVocabPreludeName kRustVocabPrelude[];
extern const size_t kRustVocabPreludeCount;
extern const RustVocabSupertrait kRustVocabSupertraits[];
extern const size_t kRustVocabSupertraitCount;
extern const RustVocabEntry kRustVocabKeywords[];
extern const size_t kRustVocabKeywordCount;
extern const RustVocabEntry kRustVocabAttributes[];
extern const size_t kRustVocabAttributeCount;

#ifdef __cplusplus
}
#endif
#endif
