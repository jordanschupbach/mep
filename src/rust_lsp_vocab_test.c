// Windowless test for rust_lsp_vocab_query.c -- the generated Rust standard
// library vocabulary behind mep-rust-lsp. CHECK(), never assert(): the
// Release build strips assert().
#include "rust_lsp_vocab_query.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_checks = 0;

static void Check(bool ok, const char *expr, int line) {
    g_checks++;
    if (ok) return;
    fprintf(stderr, "CHECK FAILED: %s at %s:%d\n", expr, __FILE__, line);
    abort();
}

#define CHECK(c) Check((c), #c, __LINE__)

static bool Contains(const char *text, const char *needle) {
    return text && strstr(text, needle);
}

static bool Is(const RustVocabEntry *entry, RustVocabKind kind) { return entry && entry->kind == kind; }

static bool HasMember(const RustMemberRefs *members, const char *name, const char *via) {
    for (size_t i = 0; i < members->len; ++i) {
        const RustMemberRef *member = &members->items[i];
        if (strcmp(member->entry->name, name) != 0) continue;
        if (*via ? member->via && strcmp(member->via->trait, via) == 0 : !member->via) return true;
    }
    return false;
}

static bool TypeHas(const char *type, bool blanket, const char *name, const char *via) {
    RustMemberRefs members = rust_vocab_type_members(sv_from_cstr(type), blanket);
    bool found = HasMember(&members, name, via);
    array_free(&members);
    return found;
}

static bool PathIs(const char *path, const char *expected) {
    Str canonical = rust_vocab_canonical_path(sv_from_cstr(path));
    bool matches = sv_eq_cstr(str_view(&canonical), expected);
    str_free(&canonical);
    return matches;
}

static size_t PreludeCount(StrView name, int edition) {
    RustPrelude entries = rust_vocab_prelude(name, edition);
    size_t count = entries.len;
    array_free(&entries);
    return count;
}

static bool HasPrelude(int edition, const char *name) { return PreludeCount(sv_from_cstr(name), edition) > 0; }

static void TestTable(void) {
    CHECK(kRustVocabCount > 4000);
    // Sorted by path, then name: binary search depends on it.
    for (size_t i = 1; i < kRustVocabCount; ++i) {
        const RustVocabEntry a = kRustVocab[i - 1];
        const RustVocabEntry b = kRustVocab[i];
        const int c = strcmp(a.path, b.path);
        CHECK(c < 0 || (c == 0 && strcmp(a.name, b.name) <= 0));
    }
}

static void TestSpotChecks(void) {
    const RustVocabEntry *e = rust_vocab_find(SV_LIT("std::vec::Vec::push"));
    CHECK(Is(e, RUST_VOCAB_METHOD));
    CHECK(Contains(e->signature, "pub fn push(&mut self, value: T)"));
    CHECK(Contains(e->doc, "Appends an element"));
    CHECK(strcmp(e->since, "1.0.0") == 0);

    e = rust_vocab_find_member(SV_LIT("std::vec::Vec"), SV_LIT("with_capacity"));
    CHECK(Is(e, RUST_VOCAB_ASSOC_FN));
    CHECK(Contains(e->signature, "with_capacity(capacity: usize) -> Self"));

    e = rust_vocab_find(SV_LIT("std::option::Option::map"));
    CHECK(Is(e, RUST_VOCAB_METHOD));
    CHECK(Contains(e->signature, "where F: FnOnce(T) -> U"));

    e = rust_vocab_find(SV_LIT("std::result::Result::unwrap_or_else"));
    CHECK(Is(e, RUST_VOCAB_METHOD));

    e = rust_vocab_find(SV_LIT("i32::checked_add"));
    CHECK(Is(e, RUST_VOCAB_METHOD));
    CHECK(Contains(e->signature, "checked_add(self, rhs: Self) -> Option<Self>"));
    CHECK(Is(rust_vocab_find(SV_LIT("u8::is_ascii_digit")), RUST_VOCAB_METHOD));
    CHECK(Is(rust_vocab_find(SV_LIT("str::split_whitespace")), RUST_VOCAB_METHOD));
    CHECK(Is(rust_vocab_find(SV_LIT("std::primitive::i32")), RUST_VOCAB_PRIMITIVE));
    CHECK(Is(rust_vocab_find(SV_LIT("i32::MAX")), RUST_VOCAB_ASSOC_CONST));

    e = rust_vocab_find(SV_LIT("std::string::String::from_utf8"));
    CHECK(Is(e, RUST_VOCAB_ASSOC_FN));
    CHECK(Contains(e->signature, "Result<String, FromUtf8Error>"));

    e = rust_vocab_find(SV_LIT("std::collections::HashMap::entry"));
    CHECK(Is(e, RUST_VOCAB_METHOD));
    CHECK(Is(rust_vocab_find(SV_LIT("std::fs::read_to_string")), RUST_VOCAB_FN));
    CHECK(Is(rust_vocab_find(SV_LIT("std::io::Write::write_all")), RUST_VOCAB_METHOD));
    CHECK(Is(rust_vocab_find(SV_LIT("std::iter::Iterator::filter_map")), RUST_VOCAB_METHOD));
    CHECK(Is(rust_vocab_find(SV_LIT("std::thread::spawn")), RUST_VOCAB_FN));
    CHECK(Contains(rust_vocab_find(SV_LIT("std::thread::spawn"))->signature, "F: FnOnce() -> T + Send + 'static"));

    // Arc::clone comes from Clone, through an impl row.
    CHECK(rust_vocab_implements(SV_LIT("std::sync::Arc"), SV_LIT("std::clone::Clone")));
    CHECK(TypeHas("std::sync::Arc", false, "clone", "std::clone::Clone"));

    // Macros, keywords, attributes.
    e = rust_vocab_macro(SV_LIT("println"));
    CHECK(Is(e, RUST_VOCAB_MACRO));
    CHECK(strcmp(e->path, "std::println") == 0);
    CHECK(Contains(e->signature, "macro_rules! println"));
    CHECK(e->in_prelude);
    CHECK(Is(rust_vocab_macro(SV_LIT("vec!")), RUST_VOCAB_MACRO));
    CHECK(Contains(rust_vocab_macro(SV_LIT("matches"))->signature, "$pattern:pat"));
    CHECK(Is(rust_vocab_macro(SV_LIT("assert_eq")), RUST_VOCAB_MACRO));
    CHECK(Is(rust_vocab_macro(SV_LIT("format")), RUST_VOCAB_MACRO));
    RustEntries macros = rust_vocab_macros();
    CHECK(macros.len > 30);
    array_free(&macros);

    e = rust_vocab_named_entry(kRustVocabKeywords, kRustVocabKeywordCount, SV_LIT("match"));
    CHECK(Is(e, RUST_VOCAB_KEYWORD));
    CHECK(Contains(e->doc, "pattern"));
    CHECK(Is(rust_vocab_named_entry(kRustVocabKeywords, kRustVocabKeywordCount, SV_LIT("Self")), RUST_VOCAB_KEYWORD));
    CHECK(Is(rust_vocab_named_entry(kRustVocabKeywords, kRustVocabKeywordCount, SV_LIT("yield")), RUST_VOCAB_KEYWORD));
    CHECK(strcmp(rust_vocab_named_entry(kRustVocabKeywords, kRustVocabKeywordCount, SV_LIT("async"))->since, "2018") == 0);
    CHECK(rust_vocab_named_entry(kRustVocabKeywords, kRustVocabKeywordCount, SV_LIT("matchx")) == NULL);

    e = rust_vocab_named_entry(kRustVocabAttributes, kRustVocabAttributeCount, SV_LIT("derive"));
    CHECK(Is(e, RUST_VOCAB_ATTRIBUTE));
    CHECK(Contains(e->signature, "#[derive("));
    CHECK(Is(rust_vocab_named_entry(kRustVocabAttributes, kRustVocabAttributeCount, SV_LIT("inline")), RUST_VOCAB_ATTRIBUTE));
    CHECK(Is(rust_vocab_named_entry(kRustVocabAttributes, kRustVocabAttributeCount, SV_LIT("cfg")), RUST_VOCAB_ATTRIBUTE));
    CHECK(Is(rust_vocab_named_entry(kRustVocabAttributes, kRustVocabAttributeCount, SV_LIT("test")), RUST_VOCAB_ATTRIBUTE));
}

static void TestPaths(void) {
    // core:: / alloc:: / re-export paths resolve to the canonical std one.
    CHECK(PathIs("core::option::Option", "std::option::Option"));
    CHECK(PathIs("alloc::vec::Vec", "std::vec::Vec"));
    CHECK(PathIs("std::prelude::v1::Vec", "std::vec::Vec"));
    CHECK(PathIs("std::collections::hash_map::HashMap", "std::collections::HashMap"));
    CHECK(PathIs("::std::vec::Vec", "std::vec::Vec"));
    CHECK(PathIs("std::prelude::v1::Some", "std::option::Option::Some"));
    CHECK(PathIs("no::such::thing", ""));
    CHECK(Is(rust_vocab_find(SV_LIT("core::option::Option::Some")), RUST_VOCAB_VARIANT));
    CHECK(Is(rust_vocab_find(SV_LIT("alloc::string::String::push_str")), RUST_VOCAB_METHOD));
    CHECK(Is(rust_vocab_find(SV_LIT("core::iter::Iterator")), RUST_VOCAB_TRAIT));
    CHECK(rust_vocab_find(SV_LIT("std::vec::Vec::no_such_method")) == NULL);
    CHECK(rust_vocab_find(SV_LIT("")) == NULL);

    // std::vec is a module and a macro; Find prefers the module, FindAll has both.
    CHECK(Is(rust_vocab_find(SV_LIT("std::vec")), RUST_VOCAB_MODULE));
    RustEntries vec_entries = rust_vocab_find_all(SV_LIT("std::vec"));
    CHECK(vec_entries.len == 2);
    array_free(&vec_entries);
    // Clone: the trait and the derive.
    bool trait = false, derive = false;
    RustEntries clones = rust_vocab_find_all(SV_LIT("std::clone::Clone"));
    for (size_t i = 0; i < clones.len; ++i) {
        const RustVocabEntry *x = clones.items[i];
        trait |= x->kind == RUST_VOCAB_TRAIT;
        derive |= x->kind == RUST_VOCAB_DERIVE;
    }
    array_free(&clones);
    CHECK(trait && derive);
}

static void TestMembers(void) {
    // Module members include re-exports (std::collections's BTreeMap comes from alloc).
    bool hashmap = false, btreemap = false, nested = false;
    RustModuleMembers collections = rust_vocab_module_members(SV_LIT("std::collections"));
    for (size_t i = 0; i < collections.len; ++i) {
        const RustModuleMember m = collections.items[i];
        hashmap |= sv_eq_cstr(m.name, "HashMap") && m.entry->kind == RUST_VOCAB_STRUCT;
        btreemap |= sv_eq_cstr(m.name, "BTreeMap");
        nested |= sv_find(m.name, SV_LIT("::"), 0) != SV_NPOS;
    }
    array_free(&collections);
    CHECK(hashmap && btreemap && !nested);
    bool read = false;
    RustModuleMembers io = rust_vocab_module_members(SV_LIT("std::io::prelude"));
    for (size_t i = 0; i < io.len; ++i) {
        const RustModuleMember m = io.items[i];
        read |= sv_eq_cstr(m.name, "Read") && m.entry->kind == RUST_VOCAB_TRAIT;
    }
    array_free(&io);
    CHECK(read);
    RustModuleMembers not_module = rust_vocab_module_members(SV_LIT("std::vec::Vec"));
    CHECK(not_module.len == 0);
    array_free(&not_module);  // not a module

    // Own members: variants, fields, inherent methods, trait items.
    bool some = false;
    RustEntries options = rust_vocab_own_members(SV_LIT("std::option::Option"));
    for (size_t i = 0; i < options.len; ++i) {
        const RustVocabEntry *x = options.items[i];
        some |= x->kind == RUST_VOCAB_VARIANT && strcmp(x->name, "Some") == 0;
    }
    array_free(&options);
    CHECK(some);
    CHECK(Is(rust_vocab_find(SV_LIT("std::ops::Range::start")), RUST_VOCAB_FIELD));
    CHECK(Is(rust_vocab_find(SV_LIT("std::iter::Iterator::Item")), RUST_VOCAB_ASSOC_TYPE));
    RustEntries iterator_entries = rust_vocab_own_members(SV_LIT("std::iter::Iterator"));
    CHECK(iterator_entries.len > 50);
    array_free(&iterator_entries);

    // Trait members through impls; blanket impls only on request.
    RustMemberRefs vec = rust_vocab_type_members(SV_LIT("std::vec::Vec"), false);
    CHECK(HasMember(&vec, "push", ""));
    CHECK(HasMember(&vec, "clone", "std::clone::Clone"));
    CHECK(HasMember(&vec, "default", "std::default::Default"));
    CHECK(HasMember(&vec, "into_iter", "std::iter::IntoIterator"));
    CHECK(HasMember(&vec, "extend", "std::iter::Extend"));
    CHECK(!HasMember(&vec, "to_string", "std::string::ToString"));
    CHECK(TypeHas("std::string::String", true, "into", "std::convert::Into"));
    CHECK(TypeHas("std::string::String", true, "to_string", "std::string::ToString"));

    array_free(&vec);

    // Deref: Vec -> [T] (slice methods), String -> str.
    CHECK(sv_eq_cstr(rust_vocab_deref_target(SV_LIT("std::vec::Vec")), "slice"));
    CHECK(sv_eq_cstr(rust_vocab_deref_target(SV_LIT("alloc::string::String")), "str"));
    CHECK(sv_eq_cstr(rust_vocab_deref_target(SV_LIT("std::path::PathBuf")), "std::path::Path"));
    CHECK(Is(rust_vocab_find_member(SV_LIT("slice"), SV_LIT("iter")), RUST_VOCAB_METHOD));
    CHECK(Is(rust_vocab_find_member(SV_LIT("slice"), SV_LIT("to_vec")), RUST_VOCAB_METHOD));  // alloc's impl [T]
    CHECK(Is(rust_vocab_find_member(SV_LIT("str"), SV_LIT("to_uppercase")), RUST_VOCAB_METHOD));  // alloc's impl str
    CHECK(Is(rust_vocab_find_member(SV_LIT("f64"), SV_LIT("sqrt")), RUST_VOCAB_METHOD));  // std's impl f64

    // Impl rows carry the associated types.
    bool into_iter = false;
    RustImpls impls = rust_vocab_impls(SV_LIT("std::vec::Vec"));
    for (size_t i = 0; i < impls.len; ++i) {
        const RustVocabImpl *r = impls.items[i];
        if (strcmp(r->trait, "std::iter::IntoIterator") == 0 && Contains(r->assoc, "Item = T"))
            into_iter = true;
    }
    array_free(&impls);
    CHECK(into_iter);
    RustImpls implementors = rust_vocab_implementors(SV_LIT("std::iter::Iterator"));
    CHECK(implementors.len > 50);
    array_free(&implementors);
    CHECK(!rust_vocab_implements(SV_LIT("std::rc::Rc"), SV_LIT("std::marker::Send")));

    // Supertraits.
    bool partial = false;
    RustSupertraits supers = rust_vocab_supertraits(SV_LIT("std::cmp::Ord"));
    for (size_t i = 0; i < supers.len; ++i) {
        StrView s = supers.items[i];
        partial |= sv_eq_cstr(s, "std::cmp::PartialOrd");
    }
    array_free(&supers);
    CHECK(partial);
}

static void TestPrelude(void) {
    CHECK(HasPrelude(2015, "Vec") && HasPrelude(2015, "Option") && HasPrelude(2015, "Some") && HasPrelude(2015, "Iterator"));
    CHECK(!HasPrelude(2018, "TryFrom") && HasPrelude(2021, "TryFrom") && HasPrelude(2024, "TryFrom"));
    CHECK(!HasPrelude(2021, "Future") && HasPrelude(2024, "Future"));
    CHECK(HasPrelude(2021, "FromIterator"));
    CHECK(!HasPrelude(2021, "HashMap"));
    RustPrelude some = rust_vocab_prelude(SV_LIT("Some"), 2021);
    CHECK(some.len && some.items[0]->kind == RUST_VOCAB_VARIANT);
    CHECK(strcmp(some.items[0]->path, "std::option::Option::Some") == 0);
    array_free(&some);
    CHECK(PreludeCount(SV_LIT("Clone"), 2021) == 2);
    CHECK(PreludeCount((StrView){0}, 2024) > PreludeCount((StrView){0}, 2015));
    CHECK(rust_vocab_find(SV_LIT("std::vec::Vec"))->in_prelude);
    CHECK(!rust_vocab_find(SV_LIT("std::collections::HashMap"))->in_prelude);
}

static void TestFlags(void) {
    // Deprecated: std::mem::uninitialized; the old std::i32 module constants.
    const RustVocabEntry *e = rust_vocab_find(SV_LIT("std::mem::uninitialized"));
    CHECK(e != NULL && e->deprecated);
    CHECK(Contains(e->doc, "Deprecated since"));
    CHECK(!rust_vocab_find(SV_LIT("std::vec::Vec::push"))->deprecated);
    // Unstable items are not listed.
    CHECK(rust_vocab_find_member(SV_LIT("std::vec::Vec"), SV_LIT("push_within_capacity")) == NULL);
    CHECK(rust_vocab_find(SV_LIT("std::intrinsics")) == NULL);
    // An unstable const fn is shown without `const`.
    CHECK(!Contains(rust_vocab_find(SV_LIT("std::vec::Vec::push"))->signature, "const"));
    CHECK(Contains(rust_vocab_find(SV_LIT("std::vec::Vec::new"))->signature, "pub const fn new()"));
    // Never a trigraph or a raw HTML entity in the docs.
    for (size_t i = 0; i < kRustVocabCount; ++i) CHECK(!Contains(kRustVocab[i].doc, "&minus;"));
    CHECK(strcmp(rust_vocab_kind_name(RUST_VOCAB_ASSOC_FN), "associated function") == 0);
}

int main(void) {
    TestTable();
    TestSpotChecks();
    TestPaths();
    TestMembers();
    TestPrelude();
    TestFlags();
    printf("rust_lsp_vocab_test: %d checks passed\n", g_checks);
    return 0;
}
