#ifndef MEP_APL_LSP_H
#define MEP_APL_LSP_H

// The analysis half of mep's own APL language server (the wire half is
// apl_lsp_server.c, the `mep-apl-lsp` binary; the `apl_ls` entry in
// builtin_lua.c's mep.lsp_servers spawns it). Everything here is a pure function
// of the document text (plus, for cross-file answers, the other files'
// analyses: AplLspWorkspace), so the whole server is testable without a
// client (apl_lsp_test.c). Positions are 0-based lines and 0-based byte
// columns (`positionEncoding: "utf-8"`).
//
// GNU APL and Dyalog APL: tradfns (∇ header ... ∇, or a Dyalog .aplf/.aplo
// file whose first line is the header), dfns and dops assigned to names,
// :Namespace / :Class scripts, Dyalog control structures, labels.
//
// Documentation is the APL convention: the ⍝ lines right after a tradfn's
// header (or right after a dfn's opening `name←{` line), or a ⍝ block right
// before `name←{`. Hover, completion, signature help and --doc show it as
// Markdown.

#include "apl_lsp_analysis.h"
#include "apl_lsp_edits.h"
#include "apl_lsp_hover.h"
#include "apl_lsp_queries.h"
#include "apl_lsp_symbols.h"

#endif  // MEP_APL_LSP_H
