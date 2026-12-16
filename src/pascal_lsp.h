#ifndef MEP_PASCAL_LSP_H
#define MEP_PASCAL_LSP_H

// The analysis half of mep's own Pascal language server (Free Pascal, Delphi;
// the wire half is pascal_lsp_server.c, the `mep-pascal-lsp` binary; the
// `pascal_ls` entry in builtin_lua.c's kBuiltinLsp spawns it). Everything here is a
// function of the document text plus the workspace index, so the whole server
// is testable without a client (pascal_lsp_test.c). Positions are 0-based
// lines and 0-based byte columns (`positionEncoding: "utf-8"`).
//
// Pascal is case-insensitive: every name lookup here is too (`tdataframe.select`
// finds `TDataFrame.Select`).
//
//   diagnostics   syntax errors (tree-sitter-pascal ERROR/MISSING nodes);
//   declarations  units and programs, classes, records, objects, interfaces,
//                 helpers, enumerations and their values, type aliases and
//                 procedural types, routines (also methods declared in a class
//                 and their bodies in the implementation section), properties,
//                 fields, variables and constants, with their doc comments
//                 (`///` XML documentation: <summary>, <remarks>, <param>,
//                 <returns>, <c>, <code>, <see cref>; `{** }` and plain
//                 comments just above as a fallback), read from the document,
//                 the workspace's .pas/.pp/.lpr/.dpr/.inc files and
//                 MEP_PASCAL_PATH (colon-separated directories or files) by a
//                 token walk (the native Pascal lexer), fast enough for a
//                 generated 95k-line unit at startup;
//   types         receivers are typed from declarations: variables, fields,
//                 parameters, `Self`, `Result`, routine results, property
//                 types, `TFoo.Create(...)`, casts `TFoo(x)` and `x as TFoo`,
//                 array elements `a[i]`, chains; members come from the type,
//                 its ancestors (TObject's last) and its helpers;
//   features      completion (members after `.`, else locals, members of the
//                 enclosing class, declarations, keywords, System routines),
//                 hover, signature help, definition (across files; a method's
//                 declaration and its body), references/rename
//                 (document-wide; locals within their routine), outline,
//                 folding, formatting (pascal_format.h).

#include "pascal_lsp_query.h"

#endif  // MEP_PASCAL_LSP_H
