#ifndef MEP_PL_DIALECT_H
#define MEP_PL_DIALECT_H

// `.pl` is both Perl's and Prolog's extension (datamunge has examples/perl/
// *.pl and examples/prolog/*.pl side by side). PlDialect reads the start of a
// file and names its language: Perl by default, Prolog only on clear
// evidence -- a `swipl`/`prolog` #! line, or `:-` directives and clauses with
// no Perl statement before them. One place to extend when another language
// claims the extension: mep-perl-lsp (its workspace index skips Prolog
// files, and a Prolog document gets no Perl diagnostics), mep.format_perl
// and mep.pl_dialect (lua_bind_register.c; the Perl UI mode and the LSP attach use
// it, after the Lua-side mep.pl_dialect_detectors), mep-prolog-lsp (its
// index takes only the Prolog .pl files), the grammar a .pl is highlighted
// with (builtin_lua.c's mep.syntax_filetype: 'prolog'), the formatter, run and
// org-babel keys, and gc's comment marker (editor_impl_5.c's CommentFiletypeOf).

#include <ctype.h>
#include <stdbool.h>

#include "base/str.h"

/** @brief "perl" or "prolog": the language of a .pl file, from its first 8 KB. */
const char *pl_dialect(StrView text);

#endif  // MEP_PL_DIALECT_H
