#ifndef MEP_RUST_LSP_INDEX_H
#define MEP_RUST_LSP_INDEX_H

// The declaration half of mep-rust-lsp (internal to rust_lsp.c and
// rust_lsp_index.c): the items of a Rust file read from rust_lex's tokens
// -- modules, structs/enums/unions with their fields and variants, traits,
// impl blocks and their members, functions, consts, statics, type aliases,
// macro_rules! -- each with its signature (the declaration without its
// body), its /// docs and its position (rust_lsp_index_scan.h's
// RustIndexedFile); and the workspace index over the .rs files of the
// Cargo packages under the workspace roots (rust_lsp_workspace.h).
//
// A token walk rather than the full parser: it is fast enough to index a
// generated 85k-line lib.rs at startup and keeps going over broken code.

#include "rust_lsp_index_scan.h"
#include "rust_lsp_workspace.h"

/** @brief "struct", "method", ... for a RUST_INDEX_* kind. */
const char *rust_lsp_item_kind_name(unsigned kind);

/** @brief The items of `text` into `*file` (release with rust_index_file_free); `crate`/`module`
 *  name the file's place ("" when unknown). Aborts when out of memory. */
void rust_lsp_extract_file(StrView text, StrView path, StrView crate, StrView module, RustIndexedFile *file);

// --- Cargo ------------------------------------------------------------------------------------

/** @brief An absolute, lexically normal path (symlinks kept). Owned. */
Str rust_lsp_canonical(StrView path);
/** @brief The nearest Cargo.toml in `dir` or an ancestor, or "". Owned. */
Str rust_lsp_find_manifest(StrView dir);
/** @brief The crate name and module path of a file (from its package's Cargo.toml and layout),
 *  replacing `*crate` and `*module` (both initialised). */
void rust_lsp_crate_and_module(StrView path, Str *crate, Str *module);
/**
 * @brief The shell line that runs (verb "run"), builds ("build") or tests ("test") FILE with cargo:
 * `cd 'PKG' && cargo run --example NAME` for a file in examples/ (or a [[example]] whose path it
 * is), `--bin NAME` for src/bin/NAME.rs or a [[bin]], `cargo test --test NAME` for tests/NAME.rs,
 * else plain `cargo run`. "" when no Cargo.toml is above FILE. Owned.
 */
Str rust_lsp_index_cargo_command(StrView file, StrView verb);

// --- The workspace index -------------------------------------------------------------------------

/** @brief Indexes the Cargo packages under `roots` (and MEP_RUST_PATH); replaces the index. */
void rust_lsp_index_set_workspace(const StrView *roots, size_t count);
/** @brief Indexes the Cargo workspace or package holding `file` if it is not indexed yet. */
void rust_lsp_index_ensure_for(StrView file);
/** @brief Adds or re-reads one file. */
void rust_lsp_index_add_file(StrView path);
/** @brief Every indexed file, by canonical path. Free the array with array_free; the records
 *  borrow the index and stay valid until it next changes. */
RustWorkspaceIndexedFiles rust_lsp_indexed_files(void);
/** @brief Bumped whenever the index changes (lookup tables rebuild on it). */
unsigned rust_lsp_index_generation(void);

#endif  // MEP_RUST_LSP_INDEX_H
