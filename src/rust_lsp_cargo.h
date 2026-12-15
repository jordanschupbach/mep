#ifndef RUST_LSP_CARGO_H
#define RUST_LSP_CARGO_H

#include "base/array.h"
#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct { Str key, value; } RustCargoEntry;
typedef ARRAY(RustCargoEntry) RustCargoEntries;
typedef struct { Str name; RustCargoEntries entries; } RustCargoTable;
typedef ARRAY(RustCargoTable) RustCargoManifest;

RustCargoManifest rust_cargo_read_manifest(StrView text);
void rust_cargo_free_manifest(RustCargoManifest* manifest);
const RustCargoTable* rust_cargo_find_table(const RustCargoManifest* manifest, StrView name);
StrView rust_cargo_value(const RustCargoTable* table, StrView key);
bool rust_cargo_next_string(StrView value, size_t* cursor, StrView* string);
StrView rust_cargo_dependency_path(const RustCargoEntry* entry);

typedef struct { Str crate, module; } RustCargoModule;
RustCargoModule rust_cargo_module(const RustCargoManifest* manifest, StrView relative, StrView stem,
                                  const StrView* parts, size_t count);
Str rust_cargo_command(const RustCargoManifest* manifest, StrView package, StrView verb,
                       StrView relative, StrView stem, const StrView* parts, size_t count,
                       bool under_examples);

#ifdef __cplusplus
}
#endif

#endif
