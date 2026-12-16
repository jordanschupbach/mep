#pragma once

// mep-zig-lsp's semantic checks: the part of Zig's own AstGen
// (lib/std/zig/AstGen.zig, MIT, Copyright (c) Zig contributors) that
// `zig ast-check` reports without types -- scopes and names (undeclared
// identifiers, unused locals/parameters/captures, `var` never mutated,
// pointless discards, shadowing, redeclaration), labels, container member
// names, builtin names and arities, number/string/char literal checks,
// `return`/`try`/`break`/`continue` placement, unreachable code -- ported
// decision for decision so the messages, positions and the per-declaration
// "stop at the first hard error" behaviour are AstGen's own.
//
// It also records what the language server needs from the same walk: which
// declaration every identifier resolves to, and the scopes with the names
// visible in each (for completion).
//
// Pure: no I/O; works on a tree from zig_parse_state.h. Only run it
// on a tree without parse errors (AstGen does not run otherwise).

#include "zig_check_result.h"

/* Check a parse-error-free AST. The caller frees the returned records. */
ZigCheckResult zig_check_run(ZigAstView tree, StrView source, bool zon);

