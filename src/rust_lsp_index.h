#ifndef MEP_RUST_LSP_INDEX_H
#define MEP_RUST_LSP_INDEX_H

// The declaration half of mep-rust-lsp (internal to rust_lsp.cpp and
// rust_lsp_index.cpp): the items of a Rust file read from rust_lex's tokens
// -- modules, structs/enums/unions with their fields and variants, traits,
// impl blocks and their members, functions, consts, statics, type aliases,
// macro_rules! -- each with its signature (the declaration without its
// body), its /// docs and its position; and the workspace index over the
// .rs files of the Cargo packages under the workspace roots.
//
// A token walk rather than the full parser: it is fast enough to index a
// generated 85k-line lib.rs at startup and keeps going over broken code.

#include <map>
#include <memory>
#include <string>
#include <vector>

#include "rust_lsp_index_scan.h"

namespace rustlsp {

enum class ItemKind {
    Module = RUST_INDEX_Module,
    Struct = RUST_INDEX_Struct,
    Enum = RUST_INDEX_Enum,
    Union = RUST_INDEX_Union,
    Trait = RUST_INDEX_Trait,
    Impl = RUST_INDEX_Impl,
    Fn = RUST_INDEX_Fn,
    Method = RUST_INDEX_Method,
    AssocFn = RUST_INDEX_AssocFn,
    Const = RUST_INDEX_Const,
    Static = RUST_INDEX_Static,
    TypeAlias = RUST_INDEX_TypeAlias,
    AssocType = RUST_INDEX_AssocType,
    AssocConst = RUST_INDEX_AssocConst,
    Macro = RUST_INDEX_Macro,
    Field = RUST_INDEX_Field,
    Variant = RUST_INDEX_Variant,
};

const char *ItemKindName(ItemKind k);  // "struct", "method", ...

struct Param {
    std::string name;  // the pattern ("x", "mut x", "(a, b)")
    std::string type;
    std::string text;  // as written, whitespace collapsed ("x: &[f64]")
};

struct Item {
    ItemKind kind = ItemKind::Fn;
    std::string name;       // for an Impl: its self type's name
    std::string owner;      // the type or trait of a member (field, variant, assoc item); "" for free items
    std::string trait;      // Impl / member of `impl Trait for Type`: the trait's name
    std::string module;     // module path: "datamunge", "datamunge::rosetta"
    std::string signature;  // the declaration without its body, whitespace collapsed
    std::string doc;        // markdown (the /// lines)
    std::string type;       // fn: return type ("" for ()); field/const/static: its type; alias / assoc type: target
    std::vector<Param> params;  // fn: the parameters after self
    std::vector<std::string> generics;  // the item's generic parameter names (struct Foo<T> -> T)
    bool has_self = false;  // fn with a self receiver
    bool is_pub = false;
    int line = 0, col = 0;  // the name (0-based line, byte column)
    int start_line = 0;     // the item's first line (attributes excluded)
    int end_line = 0;       // its last line
    int depth = 0;          // nesting: members of an impl/trait/mod are one deeper
};

struct FileIndex {
    std::string path;
    std::string crate;       // the package's crate name (dashes as underscores)
    std::string module;      // the file's module path
    std::string module_doc;  // the //! docs
    std::vector<Item> items;
    std::map<std::string, std::string> uses;  // `use a::b::C as D;` -> D => a::b::C
    std::vector<std::string> globs;            // `use a::b::*;` -> a::b
};

/** @brief The items of `text`; `crate`/`module` name the file's place ("" when unknown). */
std::shared_ptr<FileIndex> ExtractFile(const std::string &text, const std::string &path, const std::string &crate,
                                       const std::string &module);

/** @brief Whitespace runs to one space, trimmed, `( ` / ` )` / ` ,` / `, )` tidied. */
std::string Collapse(const std::string &s);

// --- Cargo ------------------------------------------------------------------------------------

/** @brief The nearest Cargo.toml in `dir` or an ancestor, or "". */
std::string FindManifest(const std::string &dir);
/** @brief The crate name and module path of a file (from its package's Cargo.toml and layout). */
void CrateAndModule(const std::string &path, std::string *crate, std::string *module);

/**
 * @brief The shell line that runs (verb "run"), builds ("build") or tests ("test") FILE with cargo:
 * `cd 'PKG' && cargo run --example NAME` for a file in examples/ (or a [[example]] whose path it
 * is), `--bin NAME` for src/bin/NAME.rs or a [[bin]], `cargo test --test NAME` for tests/NAME.rs,
 * else plain `cargo run`. "" when no Cargo.toml is above FILE.
 */
std::string CargoCommand(const std::string &file, const std::string &verb);

// --- The workspace index -------------------------------------------------------------------------

/** @brief Indexes the Cargo packages under `roots` (and MEP_RUST_PATH); replaces the index. */
void SetWorkspace(const std::vector<std::string> &roots);
/** @brief Indexes the Cargo workspace or package holding `file` if it is not indexed yet. */
void EnsureIndexedFor(const std::string &file);
/** @brief Adds or re-reads one file. */
void IndexFile(const std::string &path);
/** @brief Every indexed file, by canonical path. */
std::vector<std::shared_ptr<FileIndex>> IndexedFiles();
/** @brief Bumped whenever the index changes (lookup tables rebuild on it). */
unsigned IndexGeneration();
/** @brief An absolute, lexically normal path (symlinks kept). */
std::string Canonical(const std::string &path);

}  // namespace rustlsp

#endif  // MEP_RUST_LSP_INDEX_H
