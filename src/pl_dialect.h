#ifndef MEP_PL_DIALECT_H
#define MEP_PL_DIALECT_H

// `.pl` is both Perl's and Prolog's extension (datamunge has examples/perl/
// *.pl and examples/prolog/*.pl side by side). PlDialect reads the start of a
// file and names its language: Perl by default, Prolog only on clear
// evidence -- a `swipl`/`prolog` #! line, or `:-` directives and clauses with
// no Perl statement before them. One place to extend when another language
// claims the extension: mep-perl-lsp (its workspace index skips Prolog
// files, and a Prolog document gets no Perl diagnostics), mep.format_perl
// and mep.pl_dialect (lua_env.cpp; the Perl UI mode and the LSP attach use
// it, after the Lua-side mep.pl_dialect_detectors), mep-prolog-lsp (its
// index takes only the Prolog .pl files), the grammar a .pl is highlighted
// with (main.cpp's mep.syntax_filetype: 'prolog'), the formatter, run and
// org-babel keys, and gc's comment marker (editor.cpp's CommentFiletypeOf).

#include <ctype.h>
#include <stdbool.h>

#include "base/str.h"

#ifdef __cplusplus
extern "C" {
#endif

/** @brief "perl" or "prolog": the language of a .pl file, from its first 8 KB. */
const char *pl_dialect(StrView text);

#ifdef __cplusplus
}

// --- C++ shim (C_MIGRATION_PLAN.md): goes when the last C++ caller does. ---
#include <string_view>

#include "base/cxx_shim.h"

inline const char *PlDialect(std::string_view text) { return pl_dialect(mepc::sv(text)); }
#endif

#endif  // MEP_PL_DIALECT_H
