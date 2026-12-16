#ifndef MEP_COBOL_LSP_H
#define MEP_COBOL_LSP_H

// The analysis half of mep's own COBOL language server (the wire half is
// cobol_lsp_server.c, the `mep-cobol-lsp` binary; the `cobol_ls` entry
// in builtin_lua.c's kBuiltinLsp spawns it). Everything here is a function of
// the document text and the copybooks it COPYs, so the whole server is
// testable without a client (cobol_lsp_test.c). Positions are 0-based
// lines and 0-based byte columns (`positionEncoding: "utf-8"`).
//
// What it reads: the DATA DIVISION entries (levels 01-49, 66, 77, 78, 88,
// FD/SD), the PROCEDURE DIVISION's paragraphs and sections, and every
// `COPY name` / `COPY "file.cpy"` -- resolved against the document's
// directory, then `$COBCPY` (':'-separated), then the `includeDirs`
// setting (cobc's `-I`: mep fills it from the Run button's Setup flags),
// then `$COB_COPY_DIR`, trying the name as written, upper and lower case,
// with no extension and with .cpy/.CPY/.cbl/.CBL/.cob/.COB. Copybooks
// COPY others; those are followed too (a copybook's own directory first).
// A parsed copybook -- and its name index -- is cached by path, size and
// modification time, so a 2.7 MB generated copybook is read once.
//
// Doc comments (rosetta's convention for the bindings it generates): a
// block of consecutive lines whose comment text starts with `*>>`
// documents the next data description entry (plain `*>` comments in
// between are skipped). On an 01 record the block's head is the C++
// signature and one or more `CALL "dm_x" USING ...` lines naming the
// programs that take the record (`_get`/`_set`, `_base`, a container's
// `_new`/`_size`/..., a table's `_from_table`/...), so hover / definition /
// completion work on every CALL literal as well as on the record and its
// fields; after a blank line comes the description (markdown). A record
// in a callbacks copybook has `PROCEDURE DIVISION USING ...` instead. An
// undocumented 78 right after a documented one shares its block (rosetta
// documents an enum once, above its first constant). Fixed format (`*>>`
// in columns 7-9) and free format (`*>>` anywhere, after blanks) are both
// read; see cobol_lsp_doc.h for the wrapping.

#include "cobol_lsp_complete.h"
#include "cobol_lsp_copy.h"
#include "cobol_lsp_hover.h"
#include "cobol_lsp_report.h"
#include "cobol_lsp_signature.h"

#endif  // MEP_COBOL_LSP_H
