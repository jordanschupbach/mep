#pragma once

// The analysis half of mep's own Crystal language server (the wire half is
// crystal_lsp_server_entry.c, the `mep-crystal-lsp` binary, also a command-line
// linter with `--lint FILE...`). No compiler is run: the file is read by
// mep's port of the Crystal compiler's own lexer and parser
// (crystal_parser.h -- the same syntax errors, word for word), and the
// standard library is known from a table generated from its API docs
// (crystal_lsp_stdlib.c).
//
// Scope, named rather than silently omitted:
//   - Locals are resolved the way the compiler scopes them: a `def`, a
//     type body and the file each start afresh; a block or proc literal
//     sees the locals around it and keeps its own. The parser already
//     decides whether a bare name is a local or a method call, so every
//     local this server knows is one the compiler would see.
//   - Methods and types are known by name: those the file and the rest of
//     the workspace define (CrProject), and the standard library's. Types
//     are inferred only as far as a reader can see them -- a literal,
//     `T.new`, a type declaration or restriction, a method whose return
//     type is written down -- which is what `.` completion uses; a
//     receiver whose type is not visible gets every method name known.
//   - No semantic checks (an undefined method, a type mismatch): those
//     need the whole program's type inference. The lints are syntax,
//     the parser's warnings, and what a single file shows (unused
//     locals and arguments, unreachable code, a relative `require` that
//     names no file).
//   - Macros are not expanded: a macro body is text, and only the
//     `getter`/`property`/`setter` families and `record` are understood
//     for the methods and types they define.
//
// Positions are 0-based lines and 0-based byte columns (LSP utf-8).

#include "crystal_lsp_project.h"

#include "crystal_lsp_bindings.h"
#include "crystal_lsp_completion.h"
#include "crystal_lsp_folds.h"
#include "crystal_lsp_format.h"
#include "crystal_lsp_outline.h"
#include "crystal_lsp_type_text.h"
