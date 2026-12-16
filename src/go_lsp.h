#ifndef MEP_GO_LSP_H
#define MEP_GO_LSP_H

// The analysis half of mep's own Go language server (the wire half is
// go_lsp_server.c, the `mep-go-lsp` binary; the `go_ls` entry
// in builtin_lua.c's kBuiltinLsp spawns it). Everything here is a pure function
// of the document text, so the whole server is testable without a client
// (go_lsp_test.c). Positions are 0-based lines and 0-based byte
// columns (`positionEncoding: "utf-8"`).
//
// The parser is a port of go/parser (go_parse.h): syntax errors are gofmt's
// own, message and position. Names resolve through Go's blocks within the
// one file. A declaration in another file of the same package is unresolved.

#include "go_lsp_analysis.h"
#include "go_lsp_features.h"
#include "go_lsp_format.h"
#include "go_lsp_navigation.h"

#endif  // MEP_GO_LSP_H
