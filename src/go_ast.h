#ifndef MEP_GO_AST_H
#define MEP_GO_AST_H

// Go's syntax tree, as go/ast defines it, for mep's own Go tools: the
// parser (go_parse.c, a port of go/scanner + go/parser), the formatter
// (go_printer.c, a port of go/printer) and the language server
// (go_lsp_analysis.c). The node kinds, their fields and their Pos()/End() rules
// are go/ast's, so the ported code reads like the original.
//
// Portions are a translation of Go's go/token and go/ast packages:
// Copyright 2009 The Go Authors. All rights reserved. Use of this source
// code is governed by a BSD-style license (the notice is in go_parse.c).
//
// Positions are go/token's: a Pos is a byte offset plus one in the single
// file being parsed (a FileSet holding just that file, base 1), and 0 is
// NoPos. Nodes live in the File's arena and are referred to by raw
// pointers; Expr, Stmt, Decl and Spec are all `Node *`.

#include "go_ast_nodes.h"

#endif  // MEP_GO_AST_H
