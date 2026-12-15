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

#ifdef __cplusplus
extern "C" {
#endif

typedef struct GoPrintConfig {
    unsigned mode;
    int tab_width;
    int indent;
} GoPrintConfig;

/** @brief Replaces out with the formatted AST, or sets error on excessive nesting. */
bool go_print_file(GoPrintConfig config, const int *line_starts, size_t line_count, int source_size,
                   GoAstFile *file, Str *out, Str *error);

#ifdef __cplusplus
}

// --- C++ shim
#include <string>
#include <utility>
#include <vector>

#include "base/cxx_shim.h"
#include "go_ast.h"
#include "go_sort_imports.h"

namespace goprint {

enum Mode : unsigned {
    RawFormat = GO_PRINT_RAW,
    TabIndent = GO_PRINT_TAB_INDENT,
    UseSpaces = GO_PRINT_USE_SPACES,
    SourcePos = GO_PRINT_SOURCE_POS,  // not supported (no //line directives are written)
    NormalizeNumbers = GO_PRINT_NORMALIZE_NUMBERS,
};

struct Config {
    unsigned mode = 0;
    int tabwidth = 8;
    int indent = 0;
};

using Position = GoPrintPosition;

/** @brief go/token's File for one parsed file: the line table, which SortImports may edit (MergeLine). */
class LineTable {
public:
    LineTable(std::vector<int> line_starts, int size) : lines_(std::move(line_starts)), size_(size) {}
    /** @brief FileSet.PositionFor(p, false): invalid for NoPos or a Pos outside the file. */
    Position PositionFor(goast::Pos p) const {
        const auto pos = go_line_position_bounded(lines_.data(), lines_.size(), size_, p);
        return {pos.offset, pos.line, pos.column};
    }
    int Line(goast::Pos p) const { return PositionFor(p).line; }
    /** @brief token.File.LineStart. */
    goast::Pos LineStart(int line) const { return go_line_start(lines_.data(), lines_.size(), line); }
    int LineCount() const { return static_cast<int>(lines_.size()); }
    /** @brief token.File.MergeLine: joins line `line` with the next one. */
    void MergeLine(int line) { lines_.resize(go_line_merge(lines_.data(), lines_.size(), line)); }

private:
    friend bool Fprint(const Config &, const LineTable &, goast::File *, std::string *, std::string *);
    friend void SortImports(LineTable &lines, goast::File *file);
    std::vector<int> lines_;
    int size_;
};

/** @brief The Config cmd/gofmt prints with. */
inline Config GofmtConfig() { return Config{UseSpaces | TabIndent | NormalizeNumbers, 8, 0}; }

/**
 * @brief Config.Fprint of a whole file. Returns false (and sets *error) only
 * when the tree nests deeper than this printer is willing to recurse.
 */
inline bool Fprint(const Config &cfg, const LineTable &lines, goast::File *file, std::string *out, std::string *error) {
    mepc::OwnedStr text, message;
    const bool ok = go_print_file({cfg.mode, cfg.tabwidth, cfg.indent}, lines.lines_.data(), lines.lines_.size(),
                                  lines.size_, file, text.get(), message.get());
    if (ok) *out = text.str();
    else *error = message.str();
    return ok;
}

/** @brief ast.SortImports(fset, f). */
inline void SortImports(LineTable &lines, goast::File *file) {
    GoLineTable table{lines.lines_.data(), lines.lines_.size(), lines.size_};
    go_sort_imports(&table, file);
    lines.lines_.resize(table.count);
}

}  // namespace goprint
#endif  // __cplusplus
#endif  // MEP_GO_PRINTER_H
