#ifndef MEP_GO_PRINTER_H
#define MEP_GO_PRINTER_H

// mep's port of Go's go/printer (Go 1.26: printer.go, nodes.go,
// comment.go, gobuild.go), the half of gofmt that turns a go/ast tree
// back into text, plus go/ast's SortImports, which gofmt applies before
// printing, and the parts of go/build/constraint that the //go:build line
// fixer needs. The code follows the Go source function for function so
// that the output is gofmt's byte for byte; see go_format.c for the
// cmd/gofmt driver around it.
//
// Copyright 2009 The Go Authors. All rights reserved. BSD-style license;
// the full notice is in go_parse.c.

#include "go_ast_nodes.h"
#include "go_lines.h"
#include "go_print_text.h"

typedef struct GoPrintConfig {
    unsigned mode;
    int tab_width;
    int indent;
} GoPrintConfig;

/** @brief Replaces out with the formatted AST, or sets error on excessive nesting. */
bool go_print_file(GoPrintConfig config, const int *line_starts, size_t line_count, int source_size,
                   GoAstFile *file, Str *out, Str *error);

#endif  // MEP_GO_PRINTER_H
