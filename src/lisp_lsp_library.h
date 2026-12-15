#ifndef MEP_LISP_LSP_LIBRARY_H
#define MEP_LISP_LSP_LIBRARY_H

// Project libraries for mep-lisp-lsp: what the ASDF systems next to a
// document define, read from their source rather than from a running
// image, so `(dm:multiply a b)` can show the documentation of a system
// the file loads (the Common Lisp bindings Rosetta generates for a C++
// library, typically) without starting a Lisp.
//
// Where the systems come from:
//   - the `*.asd` files of the document's project: the nearest directory
//     above the document that holds `.git` is the project root, searched
//     6 directories deep (skipping hidden directories, `build*`,
//     `node_modules`, `target`, `result*`); without a `.git` the
//     document's own directory (3 deep) and the `.asd` files directly in
//     the directories above it;
//   - `$MEP_LISP_LIBRARY` (':'-separated): directories searched the same
//     way, or `.asd` / `.lisp` files named directly;
//   - `$CL_SOURCE_REGISTRY` (':'-separated, `dir//` recursive), consulted
//     only for systems the document names (`asdf:load-system`,
//     `ql:quickload`, `require`) or packages it uses that the project
//     did not provide;
//   - last, still only for what is missing, the project root's `build*`
//     directories (8 deep), where CMake writes generated bindings.
// An `.asd` is read with mep's own reader: each `defsystem`'s name and
// its `:components` (`:file`, nested `:module`, `:pathname`) resolve to
// the `.lisp` files that are indexed. Those are read once per change
// (path, size and modification time) and only the index is kept.
//
// Nothing is read at all unless the document refers to a package other
// than COMMON-LISP / KEYWORD (a `pkg:` prefix, a `:use`, a
// `:local-nicknames` entry) or names a system it loads.

#include "lisp_lsp_library_cache.h"
#include "lisp_lsp_library_view.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Returns the owned list of ASDF files available to the document. */
StrList lisp_lib_document_asds(StrView document);

/** @brief Acquires the merged library index for the document, or returns NULL. */
LispLibCachedIndex *lisp_lib_library_for(StrView document, const StrView *packages, size_t package_count,
                                       const StrView *systems, size_t system_count);
/** @brief The view and its source records are valid while the entry is retained. */
const LispLibView *lisp_lib_library_view(const LispLibCachedIndex *entry);

#ifdef __cplusplus
}
#endif
#endif
